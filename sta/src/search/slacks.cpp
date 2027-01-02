#include "search/slacks.hpp"

#include "util/reuse.hpp"
#include "util/same_bits.hpp"

#include "model/path_groups.hpp"
#include "search/clock_groups.hpp"
#include "search/latches.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <ranges>
#include <span>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace sta::search
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::fall;
        using delaycalc::late;
        using delaycalc::rise;
        using graph::EdgeId;
        using graph::VertexId;
        using netlist::Index;

        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        bool is_set(double v) { return v == v; }

        bool applies(le::StaRiseFall rf, int r) { return rf == le::StaRiseFall::BOTH || (rf == le::StaRiseFall::RISE) == (r == rise); }
        bool applies(le::StaMinMax mm, int m) { return mm == le::StaMinMax::BOTH || (mm == le::StaMinMax::MAX) == (m == late); }
        bool applies(le::StaSetupHold sh, int m) { return sh == le::StaSetupHold::BOTH || (sh == le::StaSetupHold::SETUP) == (m == late); }

        // The tighter of two required times: the earlier for a late arrival,
        // the later for an early one.
        void tighten(double &into, double value, int mm)
        {
            if (is_set(value))
                into = !is_set(into) ? value : mm == late ? std::min(into, value) : std::max(into, value);
        }

        // What a Liberty check of this type is, and the related pin's transition.
        struct Type
        {
            CheckKind kind;
            int clock_rf;
            // The only transition of the data it is for; -1 for both.
            int data_rf = -1;
            int mm() const
            {
                return kind == CheckKind::setup || kind == CheckKind::recovery || kind == CheckKind::data_setup || kind == CheckKind::nochange_setup ? late : early;
            }
            // Against data, not a clock.
            bool data() const { return kind == CheckKind::data_setup || kind == CheckKind::data_hold; }
        };
        // (A no-change check is one for each of `mm`.)
        std::optional<Type> type_of(le::LibertyTimingType type, int mm)
        {
            using T = le::LibertyTimingType;
            // The data's pulse is around the clock's: it starts before that one and
            // ends after it. `data` and `clock`: the edges that start them.
            const auto around = [mm](int data, int clock)
            { return mm == late ? Type{CheckKind::nochange_setup, clock, data} : Type{CheckKind::nochange_hold, 1 - clock, 1 - data}; };
            switch (type)
            {
            case T::SETUP_RISING:
                return Type{CheckKind::setup, rise};
            case T::SETUP_FALLING:
                return Type{CheckKind::setup, fall};
            case T::HOLD_RISING:
                return Type{CheckKind::hold, rise};
            case T::HOLD_FALLING:
                return Type{CheckKind::hold, fall};
            case T::RECOVERY_RISING:
                return Type{CheckKind::recovery, rise};
            case T::RECOVERY_FALLING:
                return Type{CheckKind::recovery, fall};
            case T::REMOVAL_RISING:
                return Type{CheckKind::removal, rise};
            case T::REMOVAL_FALLING:
                return Type{CheckKind::removal, fall};
            case T::NON_SEQ_SETUP_RISING:
                return Type{CheckKind::data_setup, rise};
            case T::NON_SEQ_SETUP_FALLING:
                return Type{CheckKind::data_setup, fall};
            case T::NON_SEQ_HOLD_RISING:
                return Type{CheckKind::data_hold, rise};
            case T::NON_SEQ_HOLD_FALLING:
                return Type{CheckKind::data_hold, fall};
            case T::NOCHANGE_HIGH_HIGH:
                return around(rise, rise);
            case T::NOCHANGE_HIGH_LOW:
                return around(rise, fall);
            case T::NOCHANGE_LOW_HIGH:
                return around(fall, rise);
            case T::NOCHANGE_LOW_LOW:
                return around(fall, fall);
            default:
                return std::nullopt;
            }
        }

        EdgeTrain train(const Clock &clock, int edge) { return {clock.waveform, edge, clock.period}; }

        // The longest time from an edge of this kind to the clock's next edge.
        double longest(const Clock &clock, int edge)
        {
            double out = 0;
            const std::vector<double> &w = clock.waveform;
            for (std::size_t i = static_cast<std::size_t>(edge); i < w.size(); i += 2)
                out = std::max(out, (i + 1 < w.size() ? w[i + 1] : w[0] + clock.period) - w[i]);
            return out;
        }

        // "a, b, c, d, e and 3 more"
        std::string listed(const std::vector<std::string> &names)
        {
            std::string out;
            for (std::size_t i = 0; i < names.size() && i < 5; ++i)
                out += (i ? ", " : "") + names[i];
            return names.size() > 5 ? std::format("{} and {} more", out, names.size() - 5) : out;
        }

        // One capturing clock edge at an endpoint.
        struct Capture
        {
            CheckKind kind;
            int mm;
            std::uint32_t check = graph::none;
            VertexId vertex = graph::none;
            int rf = 0;
            int clock;
            int edge;
            int point = -1;
            int group;
            // At a latch, `edge` closes it and this one opens it; else -1.
            int opening = -1;
            double opened = 0; // its early arrival at `vertex`
            Spread opened_spread;
            // For a hold check of data that must hold still while a clock gate is open,
            // or through a pulse: from this edge, for this long, until `edge`; else -1.
            int still_from = -1;
            double still_for = 0;
            double arrival;
            double value[2]; // by the data's transition, derated; NaN: no such check
            double derate[2] = {1, 1};
            // `clock` and `arrival` are those of data at this pin.
            VertexId against = graph::none;
            Spread arrival_spread;
            Spread value_spread[2];
        };

        // Fills in what a hold check against the edge that ends such a time starts
        // from; false when no edge starts it.
        bool hold_from(Capture &out, const ClockPoint &point, const ClockNetwork &network)
        {
            out.still_from = opening_edge(point, out.edge, 1 - out.rf);
            // (A pulse generator makes both from one edge.)
            out.still_for = out.still_from < 0 || out.still_from == out.edge ? 0 : longest(network.clocks()[static_cast<std::size_t>(out.clock)], out.still_from);
            return out.still_from >= 0;
        }
    }

    template <typename Fn>
    void Slacks::each_reference(VertexId from, int only_clock, int mm, int rf, Fn fn) const
    {
        const Arrivals &data = *in_.arrivals;
        const ClockArrivals &clocks = data.clocks();
        const auto here = data.at(from);
        const auto wanted = [&](int clock) { return clock >= 0 && (only_clock < 0 || clock == only_clock); };
        for (const Arrival &a : here)
            if (const Tag tag = Arrivals::tag(a.tag); wanted(tag.clock) && !tag.no_latency && is_set(a.v[mm][rf]))
                fn(tag.clock, tag.edge, a.v[mm][rf], data.spread(a, mm, rf));
        for (const ClockNetwork::At &at : clocks.network().at(from))
        {
            // Where the clock has gone over into the data it is among those.
            if (!wanted(at.clock) || std::ranges::any_of(here, [&](const Arrival &a) { const Tag tag = Arrivals::tag(a.tag); return tag.clock == at.clock && tag.clock_as_data; }))
                continue;
            for (int edge : {rise, fall})
                if (const double arrival = clocks.arrival(at.clock, at.point, mm, edge, rf); is_set(arrival))
                    fn(at.clock, edge, arrival, clocks.spread(at.clock, at.point, mm, edge, rf));
        }
    }

    // Calls fn(Capture) for each check of `v` and each clock edge that makes it.
    template <typename Fn>
    void Slacks::each_capture(VertexId v, Fn fn) const
    {
        const Arrivals &data = *in_.arrivals;
        const ClockArrivals &clocks = data.clocks();
        const ClockNetwork &network = clocks.network();
        const delaycalc::DelayCalc &delays = *clocks.delays_ptr();
        const graph::TimingGraph &graph = data.graph();
        // A set_max_delay or set_min_delay also times ends without a clock.
        const auto delayed = [&](int mm) { return data.exceptions().has_delays(mm); };
        // The other data is early for setup and late for hold, as a capturing clock is.
        const auto against = [&](Capture out, int only_clock)
        {
            each_reference(out.against, only_clock, 1 - out.mm, out.rf,
                           [&](int clock, int edge, double arrival, const Spread &spread)
                           {
                               out.clock = out.group = clock;
                               out.edge = edge;
                               out.arrival = arrival;
                               out.arrival_spread = spread;
                               fn(out);
                           });
        };
        for (std::uint32_t c : graph.checks_at(v))
        {
            const graph::CheckArc &arc = graph.checks()[c];
            if (arc.related == graph::none || network.arcs_ptr()->check_disabled(c))
                continue;
            for (int mm : {early, late})
            {
                const graph::CornerBinding &binding = *in_.binding[mm];
                if (!(mm == late ? in_.setup : in_.hold) || binding.check_arc(c) < 0)
                    continue;
                const le::liberty::CompiledCell &cell = *binding.cells[arc.instance];
                const le::liberty::CompiledArc &timing = cell.arcs[static_cast<std::size_t>(binding.check_arc(c))];
                const auto type = type_of(timing.timing_type, mm);
                if (!type || type->mm() != mm)
                    continue;
                Capture out{.kind = type->kind, .mm = mm, .check = c, .vertex = arc.related, .rf = type->clock_rf};
                // The capturing clock's edge is early for setup, late for hold.
                const int clock_mm = 1 - mm;
                for (int rf : {rise, fall})
                {
                    const LibraryCheck of = type->data_rf < 0 || type->data_rf == rf ? library_check(c, mm, rf, out.rf, delays.slew(v, mm, rf)) : LibraryCheck{};
                    out.value[rf] = of.value;
                    out.value_spread[rf] = of.spread;
                    out.derate[rf] = clocks.derates().check_factor(arc.instance, mm, rf);
                }
                if (type->data())
                {
                    out.against = std::exchange(out.vertex, graph::none);
                    against(out, -1);
                    continue;
                }
                const auto enables = type->kind == CheckKind::setup || type->kind == CheckKind::hold ? data.latch_enables(v) : std::span<const LatchEnable>();
                const bool latch = std::ranges::find(enables, LatchEnable{arc.related, 1 - out.rf}) != enables.end();
                const auto group_of = [&](int own)
                {
                    return type->kind == CheckKind::recovery || type->kind == CheckKind::removal ? async_group() : cell.is_clock_gate ? clock_gating_group() : own;
                };
                if (network.at(arc.related).empty() && delayed(mm))
                {
                    out.clock = -1;
                    out.edge = 0;
                    out.group = group_of(default_group());
                    out.arrival = 0;
                    out.arrival_spread = {};
                    fn(out);
                }
                for (const ClockNetwork::At &at : network.at(arc.related))
                {
                    out.clock = at.clock;
                    out.point = at.point;
                    out.group = group_of(at.clock);
                    const ClockPoint &point = network.points(at.clock)[static_cast<std::size_t>(at.point)];
                    for (int edge : {rise, fall})
                    {
                        out.edge = edge;
                        // NaN too for a clock with no waveform.
                        out.arrival = clocks.arrival(at.clock, at.point, clock_mm, edge, out.rf);
                        out.arrival_spread = clocks.spread(at.clock, at.point, clock_mm, edge, out.rf);
                        out.opening = latch && point.reaches(edge, out.rf) ? opening_edge(point, edge, 1 - out.rf) : -1;
                        if (out.opening >= 0)
                        {
                            out.opened = clocks.arrival(at.clock, at.point, early, out.opening, 1 - out.rf);
                            out.opened_spread = clocks.spread(at.clock, at.point, early, out.opening, 1 - out.rf);
                        }
                        if (is_set(out.arrival) && (type->kind != CheckKind::nochange_hold || hold_from(out, point, network)))
                            fn(out);
                    }
                }
            }
        }
        for (auto it = std::ranges::lower_bound(data_checks_, v, {}, &DataCheck::to); it != data_checks_.end() && it->to == v; ++it)
            if (it->mm == late ? in_.setup : in_.hold)
                against(Capture{.kind = it->mm == late ? CheckKind::data_setup : CheckKind::data_hold,
                                .mm = it->mm,
                                .rf = it->from_rf,
                                .clock = -1,
                                .edge = 0,
                                .group = 0,
                                .arrival = 0,
                                .value = {it->value[rise], it->value[fall]},
                                .against = it->from},
                        it->clock);
        for (auto it = std::ranges::lower_bound(gate_checks_, v, {}, &GateCheck::enable); it != gate_checks_.end() && it->enable == v; ++it)
        {
            const int point = network.point(it->clock, it->clock_pin);
            if (point < 0)
                continue;
            const ClockPoint &at = network.points(it->clock)[static_cast<std::size_t>(point)];
            for (int mm : {early, late})
            {
                if (!(mm == late ? in_.setup : in_.hold))
                    continue;
                Capture out{.kind = mm == late ? CheckKind::setup : CheckKind::hold,
                            .mm = mm,
                            .vertex = it->clock_pin,
                            .rf = mm == late ? it->opens : 1 - it->opens,
                            .clock = it->clock,
                            .edge = 0,
                            .point = point,
                            .group = clock_gating_group(),
                            .arrival = 0,
                            .value = {it->value[mm][rise], it->value[mm][fall]}};
                for (int edge : {rise, fall})
                {
                    out.edge = edge;
                    out.arrival = clocks.arrival(it->clock, point, 1 - mm, edge, out.rf);
                    out.arrival_spread = clocks.spread(it->clock, point, 1 - mm, edge, out.rf);
                    if (!is_set(out.arrival))
                        continue;
                    if (mm == late || hold_from(out, at, network))
                        fn(out);
                }
            }
        }
        // An output port's transitions without an output delay.
        const netlist::FlatPin &pin = graph.netlist().pins()[graph.vertices()[v].pin];
        const bool port = data.exceptions().has_delays() && pin.is_port() && pin.loads() && graph.vertex(graph.vertices()[v].pin, false) == v;
        double bare[2][2] = {{0, 0}, {0, 0}};
        for (auto it = std::ranges::lower_bound(outputs_, v, {}, &Output::vertex); it != outputs_.end() && it->vertex == v; ++it)
            for (int mm : {early, late})
            {
                for (int rf : {rise, fall})
                    if (is_set(it->value.v[mm][rf]))
                        bare[mm][rf] = unset;
                if ((mm == late ? in_.setup : in_.hold) && (it->clock >= 0 || delayed(mm)))
                    fn(Capture{.kind = CheckKind::output,
                               .mm = mm,
                               .clock = it->clock,
                               .edge = it->edge,
                               .group = it->clock >= 0 ? it->clock : default_group(),
                               .arrival = it->reference[1 - mm],
                               .value = {it->value.v[mm][rise], it->value.v[mm][fall]},
                               .arrival_spread = it->spread[1 - mm]});
            }
        for (int mm : {early, late})
            if (port && (mm == late ? in_.setup : in_.hold) && delayed(mm))
                fn(Capture{.kind = CheckKind::output, .mm = mm, .clock = -1, .edge = 0, .group = default_group(), .arrival = 0, .value = {bare[mm][rise], bare[mm][fall]}});
    }

    Slacks::LibraryCheck Slacks::library_check(std::uint32_t c, int mm, int rf, int clock_rf, double slew) const
    {
        const ClockArrivals &clocks = in_.arrivals->clocks();
        const delaycalc::DelayCalc &delays = *clocks.delays_ptr();
        const graph::CheckArc &arc = clocks.network().graph().checks()[c];
        const graph::CornerBinding &binding = *in_.binding[mm];
        const le::liberty::CompiledArc &timing = binding.cells[arc.instance]->arcs[static_cast<std::size_t>(binding.check_arc(c))];
        const auto kind = rf == rise ? le::LibertyTableKind::RISE_CONSTRAINT : le::LibertyTableKind::FALL_CONSTRAINT;
        const le::liberty::CompiledTable *table = timing.table(kind);
        if (!table)
            return {};
        const delaycalc::Thresholds &thresholds = delays.thresholds(mm, arc.instance);
        // The other pin's edge is early for setup, late for hold; so is its slew.
        const le::liberty::TableArgs args{.related_transition = thresholds.to_table(delays.slew(arc.related, 1 - mm, clock_rf), clock_rf),
                                      .constrained_transition = thresholds.to_table(slew, rf)};
        LibraryCheck out{.value = delaycalc::lookup(*table, args).value};
        delaycalc::Variation v = clocks.sigmas() == 0 ? delaycalc::Variation{} : delaycalc::table_variation(timing, kind, mm == late, args, delays.options().moments);
        out.value += v.shift;
        const delaycalc::Overrides::Given *given = delays.overrides() ? delays.overrides()->check(c) : nullptr;
        if (given && is_set(given->value[mm][rf]))
            out.value = given->value[mm][rf];
        out.value *= clocks.derates().check_factor(arc.instance, mm, rf);
        if (given)
            out.value += given->added[mm][rf];
        if (v.sigma == v.sigma)
        {
            const double factor = clocks.derates().check_sigma_factor(arc.instance, mm, rf);
            v.sigma *= factor;
            v.third *= factor * factor * factor;
            // (More is less slack for hold too.)
            out.spread = clocks.derates().spread_of(v, late);
        }
        return out;
    }

    template <typename Fn>
    void Slacks::each_check(VertexId v, Fn fn) const
    {
        const auto arrivals = in_.arrivals->at(v);
        if (arrivals.empty())
            return;
        const Exceptions &exceptions = in_.arrivals->exceptions();
        const std::vector<Clock> &clocks = in_.arrivals->clocks().network().clocks();
        const auto period = [&](int clock) { return clocks[static_cast<std::size_t>(clock)].period; };
        const double sigmas = in_.arrivals->clocks().sigmas();
        each_capture(v,
                     [&](const Capture &c)
                     {
                         const int mm = c.mm;
                         for (std::size_t i = 0; i < arrivals.size(); ++i)
                         {
                             const Tag tag = Arrivals::tag(arrivals[i].tag);
                             const bool clocked = tag.clock >= 0 && c.clock >= 0;
                             if (!clocked && (c.against != graph::none || !exceptions.has_delays(mm)))
                                 continue;
                             const Pair &pair = pairs_[pair_of_[pair_index(tag.clock, tag.edge, c.clock, c.edge)]];
                             if (!pair.timed)
                                 continue;
                             // Such a hold check belongs to the edge that starts the time: that one is
                             // what paths go to, for setup and hold alike.
                             const int to_edge = c.still_from >= 0 ? c.still_from : c.edge;
                             const Pair &opening = pairs_[pair_of_[pair_index(tag.clock, tag.edge, c.clock, to_edge)]];
                             double uncertainty = pair.between[mm];
                             if (!is_set(uncertainty) && c.point >= 0 && !pin_uncertainty_[static_cast<std::size_t>(c.clock)].empty())
                                 uncertainty = pin_uncertainty_[static_cast<std::size_t>(c.clock)][static_cast<std::size_t>(c.point)].v[mm][c.edge];
                             if (!is_set(uncertainty) && c.clock >= 0)
                                 uncertainty = clock_uncertainty_[static_cast<std::size_t>(c.clock)].v[mm][c.edge];
                             if (!is_set(uncertainty))
                                 uncertainty = 0;
                             for (int rf : {rise, fall})
                             {
                                 if (!is_set(arrivals[i].v[mm][rf]) || !is_set(c.value[rf]))
                                     continue;
                                 Effect effect;
                                 if (!exceptions.empty())
                                     effect = exceptions.effect(in_.arrivals->state(arrivals[i].tag), opening.exceptions, tag.clock, tag.edge, c.clock, to_edge, v, rf, mm);
                                 // Without both clocks only a delay constrains the path.
                                 if (!effect.timed || (!clocked && !effect.delay))
                                     continue;
                                 // The same paths have an arrival with the launching clock's
                                 // latency and, where it may be needed, one without. A clock
                                 // used as data keeps its own: it is the data.
                                 const bool no_latency = effect.delay && effect.delay->ignore_clock_latency;
                                 if (tag.no_latency != (no_latency && tag.clock >= 0 && !tag.clock_as_data))
                                     continue;
                                 Relation r = pair.relation;
                                 // Data goes with the data launched together with it, not a
                                 // cycle later.
                                 if (c.against != graph::none)
                                 {
                                     r.setup -= period(c.clock);
                                     r.hold -= period(c.clock);
                                 }
                                 double opens = unset;
                                 if (clocked && c.opening >= 0)
                                 {
                                     const LatchPair &latch = in_.arrivals->latch_pair(tag, c.clock, c.opening, c.edge);
                                     r = latch.relation.closing;
                                     if (mm == late)
                                         opens = latch.relation.opening + moved({}, effect.multicycle, period(tag.clock), period(c.clock)).setup + c.opened;
                                 }
                                 // Data for the clock gate's next opening, or for the next pulse, must
                                 // not come before the last one has ended.
                                 if (clocked && c.still_from >= 0)
                                 {
                                     r = opening.relation;
                                     r.hold += c.still_for;
                                 }
                                 double launch_edge = 0;
                                 if (clocked)
                                 {
                                     r = moved(r, effect.multicycle, period(tag.clock), period(c.clock));
                                     launch_edge = mm == late ? r.setup_launch : r.hold_launch;
                                 }
                                 if (effect.delay)
                                 {
                                     (mm == late ? r.setup : r.hold) = effect.delay->value;
                                     launch_edge = tag.clock >= 0 ? clocks[static_cast<std::size_t>(tag.clock)].waveform[static_cast<std::size_t>(tag.edge)] : 0;
                                 }
                                 // The very same edge has no jitter against itself.
                                 const bool same = (mm == early || c.against != graph::none) && !effect.delay && clocked && tag.clock == c.clock && tag.edge == c.edge &&
                                                   std::abs(mm == late ? r.setup : r.hold) < 1e-6 * period(tag.clock);
                                 // Of one clock, or of two that keep their source's times.
                                 const auto shifted = [&](int clock) { return clocks[static_cast<std::size_t>(clock)].shifted; };
                                 const bool same_edge = mm == early && !effect.delay && clocked && std::abs(r.hold) < 1e-6 * std::min(period(tag.clock), period(c.clock)) &&
                                                        (tag.clock == c.clock || (!shifted(tag.clock) && !shifted(c.clock)));
                                 Check out{.kind = c.kind,
                                           .mm = mm,
                                           .endpoint = v,
                                           .launch = arrivals[i].tag,
                                           .rf = rf,
                                           .clock = c.clock,
                                           .clock_edge = c.edge,
                                           .clock_vertex = c.vertex,
                                           .clock_rf = c.rf,
                                           .against = c.against,
                                           .against_rf = c.rf,
                                           .check = c.check,
                                           .group = effect.group >= 0 ? effect.group : c.group,
                                           .launch_edge = launch_edge,
                                           .relation = mm == late ? r.setup : r.hold,
                                           .clock_arrival = no_latency && c.against == graph::none ? 0.0 : c.arrival,
                                           .uncertainty = uncertainty + (same ? 0.0 : pair.jitter[mm]),
                                           .value = c.value[rf],
                                           .derate = c.derate[rf],
                                           .arrival = arrivals[i].v[mm][rf],
                                           .same_edge = same_edge,
                                           .no_latency = no_latency,
                                           .sigmas = sigmas};
                                 if (sigmas != 0)
                                 {
                                     out.arrival_spread = in_.arrivals->spread(arrivals[i], mm, rf);
                                     out.clock_spread = no_latency && c.against == graph::none ? Spread{} : c.arrival_spread;
                                     out.value_spread = c.value_spread[rf];
                                 }
                                 if (effect.delay)
                                     out.delay = effect.delay->id;
                                 out.required = out.relation + out.clock_arrival;
                                 // An output delay is the time needed outside: before the edge
                                 // for setup, and (negative for a hold time) for hold.
                                 if (mm == late)
                                 {
                                     out.required -= out.value + out.uncertainty;
                                     // A delay instead of the clocks' edges has no limit, and without
                                     // latencies nothing to compare the opening with.
                                     if (!no_latency)
                                         out.opens = opens;
                                     if (out.at_latch() && !effect.delay)
                                         out.borrow_limit = borrow_limit(v, c.vertex, c.clock);
                                     if (is_set(out.borrow_limit))
                                     {
                                         const double limit = out.opens + out.borrow_limit;
                                         out.limited = std::max(0.0, out.required - limit);
                                         out.most_credit = std::max(0.0, limit - out.required);
                                         out.required -= out.limited;
                                         // The limit counts from the opening edge, which varies too:
                                         // whichever of the two varies more is taken.
                                         if (sigmas != 0)
                                             out.clock_spread = limited(worst(out.clock_spread, c.opened_spread - out.value_spread), sigmas);
                                     }
                                 }
                                 else
                                     out.required += (c.kind == CheckKind::output ? -out.value : out.value) + out.uncertainty;
                                 fn(i, out);
                             }
                         }
                     });
    }

    bool Slacks::captures(VertexId v) const
    {
        bool out = false;
        each_capture(v, [&](const Capture &c) { out |= c.clock >= 0; });
        return out;
    }

    std::vector<ExceptionUse> Slacks::exception_uses() const
    {
        const Exceptions &exceptions = in_.arrivals->exceptions();
        std::vector<ExceptionUse> out(exceptions.all().size());
        // The last endpoint each was counted at.
        std::vector<VertexId> matched(out.size(), graph::none), decided(matched);
        for (VertexId v = 0; v < in_.arrivals->graph().vertices().size() && !out.empty(); ++v)
        {
            const auto arrivals = in_.arrivals->at(v);
            if (arrivals.empty())
                continue;
            each_capture(v,
                         [&](const Capture &c)
                         {
                             for (const Arrival &a : arrivals)
                             {
                                 const Tag tag = Arrivals::tag(a.tag);
                                 const bool clocked = tag.clock >= 0 && c.clock >= 0;
                                 if (!clocked && (c.against != graph::none || !exceptions.has_delays(c.mm)))
                                     continue;
                                 if (!pairs_[pair_of_[pair_index(tag.clock, tag.edge, c.clock, c.edge)]].timed)
                                     continue;
                                 const int to_edge = c.still_from >= 0 ? c.still_from : c.edge;
                                 const Pair &opening = pairs_[pair_of_[pair_index(tag.clock, tag.edge, c.clock, to_edge)]];
                                 for (int rf : {rise, fall})
                                 {
                                     if (!is_set(a.v[c.mm][rf]) || !is_set(c.value[rf]))
                                         continue;
                                     Matches matches;
                                     const Effect effect = exceptions.effect(in_.arrivals->state(a.tag), opening.exceptions, tag.clock, tag.edge, c.clock, to_edge, v, rf, c.mm, &matches);
                                     if (!clocked && !effect.delay)
                                         continue;
                                     for (const std::uint32_t e : matches.all)
                                         out[e].matched += std::exchange(matched[e], v) != v;
                                     for (const std::uint32_t e : matches.deciding)
                                         out[e].decided += std::exchange(decided[e], v) != v;
                                 }
                             }
                         });
        }
        return out;
    }

    void Slacks::for_each_left_out(VertexId v, const std::function<void(const LeftOut &)> &fn) const
    {
        const Exceptions &exceptions = in_.arrivals->exceptions();
        const auto arrivals = in_.arrivals->at(v);
        if (arrivals.empty())
            return;
        each_capture(v,
                     [&](const Capture &c)
                     {
                         for (const Arrival &a : arrivals)
                         {
                             const Tag tag = Arrivals::tag(a.tag);
                             if (tag.clock < 0 || c.clock < 0)
                                 continue;
                             LeftOut out{.kind = c.kind, .mm = c.mm, .clock_vertex = c.vertex, .against = c.against, .launch = tag.clock, .capture = c.clock};
                             const bool timed = pairs_[pair_of_[pair_index(tag.clock, tag.edge, c.clock, c.edge)]].timed;
                             const int to_edge = c.still_from >= 0 ? c.still_from : c.edge;
                             const Pair &opening = pairs_[pair_of_[pair_index(tag.clock, tag.edge, c.clock, to_edge)]];
                             for (int rf : {rise, fall})
                             {
                                 if (!is_set(a.v[c.mm][rf]) || !is_set(c.value[rf]))
                                     continue;
                                 if (!timed)
                                 {
                                     fn(out);
                                     continue;
                                 }
                                 Matches matches;
                                 if (exceptions.empty() ||
                                     exceptions.effect(in_.arrivals->state(a.tag), opening.exceptions, tag.clock, tag.edge, c.clock, to_edge, v, rf, c.mm, &matches).timed)
                                     continue;
                                 // (There is always one that decides it.)
                                 out.false_path = &exceptions.all()[matches.deciding.front()];
                                 fn(out);
                             }
                         }
                     });
    }

    class SlackBuilder
    {
    public:
        SlackBuilder(const le::Root &root, Slacks &out)
            : root_(root), out_(out), data_(*out.in_.arrivals), clocks_(data_.clocks()), network_(clocks_.network()), graph_(network_.graph()),
              n_(graph_.netlist()), sdc_(*network_.sdc_ptr()), varied_(clocks_.sigmas() != 0), skewed_(clocks_.skewed())
        {
        }

        Result<void> run(util::Executor *executor)
        {
            if (auto applied = check_applied(); !applied)
                return applied;
            if (auto read = read_outputs(); !read)
                return read;
            read_data_checks();
            read_gates();
            make_pairs();
            read_borrow_limits();
            for (VertexId v = 0; v < graph_.vertices().size(); ++v)
                need_pairs(v);
            report_unexpanded();
            propagate(executor);
            for (const EndpointSlack &e : out_.endpoints_)
                out_.plain_.push_back(e.slack);
            out_.exact_.assign(out_.endpoints_.size(), unset);
            out_.bound_.assign(out_.endpoints_.size(), 0);
            if (out_.in_.crpr)
                out_.crpr_ = Crpr::build(data_.clocks_ptr(), out_.in_.crpr_any_transition, executor);
            if (out_.crpr_ || varied_)
                refine(executor);
            report_left_out();
            return {};
        }

        // Brings out_, the last result, up to date with its inputs, which it already
        // has. False when it has to be made anew: out_ is then good for nothing.
        // `swapped`: the leaves with another cell.
        Result<bool> update(const ClockNetwork &before, const std::vector<Index> &swapped, const delaycalc::DelayChanges &delays, const ClockChanges &clocks, const ArrivalChanges &arrivals,
                            std::size_t full_above, util::Executor *executor, SlackChanges &changes)
        {
            const graph::GraphChanges &other = delays.graph;
            const auto vertices = static_cast<VertexId>(graph_.vertices().size());
            // Endpoints that are gone, or other ones: these are in order.
            if (!out_.endpoints_.empty() && out_.endpoints_.back().endpoint >= other.vertices)
                return false;
            // (Other tags may need clock edges paired that never met.)
            const bool same_sdc = !other.any() && arrivals.other_tags.empty() && before.sdc_ptr() == network_.sdc_ptr();
            const auto outputs = std::exchange(out_.outputs_, {});
            if (same_sdc)
            {
                // Only the clocks' arrivals may have changed them.
                const util::HeldMessages said = out_.said_;
                if (auto read = read_outputs(); !read)
                    return std::unexpected(read.error());
                out_.said_ = said;
            }
            else if (auto same = same_constraints(); !same || !*same)
                return same;

            start_queue();
            out_.required_.resize(data_.size(), {{{unset, unset}, {unset, unset}}});
            out_.required_variance_.resize(varied_ ? data_.size() : 0, {});
            out_.required_third_.resize(skewed_ ? data_.size() : 0, {});
            forced_.assign(vertices, 0);
            const auto force = [&](VertexId v)
            {
                forced_[v] = 1;
                queue(v);
            };
            for (VertexId v = other.vertices; v < vertices; ++v)
                force(v);
            for (VertexId v : other.drivers)
                queue(v);
            for (VertexId v : arrivals.other_tags)
                force(v);
            // The checks at `v` are another's, or compare other values.
            const auto check = [&](VertexId v)
            {
                if (graph_.checks_at(v).empty() && !std::ranges::binary_search(out_.outputs_, v, {}, &Slacks::Output::vertex) &&
                    !(data_.exceptions().has_delays() && n_.pins()[graph_.vertices()[v].pin].is_port()))
                    return;
                queue(v);
            };
            if (!std::ranges::equal(outputs, out_.outputs_, [](const auto &a, const auto &b) { return a.vertex == b.vertex && a.clock == b.clock && a.edge == b.edge; }))
                return false;
            for (std::size_t i = 0; i < outputs.size(); ++i)
                if (!util::same_bits(outputs[i].reference, out_.outputs_[i].reference) || !util::same_bits(outputs[i].value.v, out_.outputs_[i].value.v) ||
                    !util::same_bits(outputs[i].spread, out_.outputs_[i].spread))
                    queue(outputs[i].vertex);
            // The checks against a clock pin are its own cell's.
            const auto checked_against = [&](VertexId related)
            {
                const Index instance = n_.pins()[graph_.vertices()[related].pin].instance;
                if (instance == netlist::none)
                    return;
                const netlist::FlatInstance &cell = n_.instances()[instance];
                for (Index pin = cell.first_pin; pin < cell.first_pin + cell.pin_count; ++pin)
                    for (const bool driver : {false, true})
                    {
                        const VertexId v = graph_.vertex(pin, driver);
                        if (std::ranges::any_of(graph_.checks_at(v), [&](std::uint32_t c) { return graph_.checks()[c].related == related; }))
                            queue(v);
                    }
            };
            for (VertexId v : delays.slews)
            {
                check(v);
                checked_against(v);
            }
            for (VertexId v : clocks.vertices)
                checked_against(v);
            if (!out_.gate_checks_.empty())
            {
                const std::unordered_set<VertexId> moved_clocks(clocks.vertices.begin(), clocks.vertices.end());
                for (const Slacks::GateCheck &g : out_.gate_checks_)
                    if (moved_clocks.contains(g.clock_pin))
                        queue(g.enable);
            }
            // Another cell's checks have other values.
            for (const Index leaf : swapped)
            {
                const netlist::FlatInstance &cell = n_.instances()[leaf];
                for (Index pin = cell.first_pin; pin < cell.first_pin + cell.pin_count; ++pin)
                    for (const bool driver : {false, true})
                        if (const VertexId v = graph_.vertex(pin, driver); !graph_.checks_at(v).empty())
                            queue(v);
            }
            // A required time is kept where there is an arrival, which may come or go.
            for (VertexId v : arrivals.vertices)
            {
                queue(v);
                if (std::ranges::binary_search(out_.data_related_, v))
                    checked_against(v);
            }
            // Data checked against data that comes at another time.
            if (!out_.data_checks_.empty())
            {
                std::unordered_multimap<VertexId, VertexId> to;
                for (const Slacks::DataCheck &c : out_.data_checks_)
                    to.emplace(c.from, c.to);
                for (const auto &list : {std::span<const VertexId>(arrivals.vertices), std::span<const VertexId>(clocks.vertices)})
                    for (VertexId v : list)
                        for (auto [it, end] = to.equal_range(v); it != end; ++it)
                            queue(it->second);
            }
            for (EdgeId e : delays.edges)
                queue(graph_.edges()[e].from);
            for (VertexId v : arrivals.ideal)
                graph_.for_each_in(v, [&](EdgeId e) { queue(graph_.edges()[e].from); });
            std::vector<VertexId> ends;
            for (EdgeId e : other.other_edges)
                ends.push_back(graph_.edges()[e].to);
            if (!repropagate(full_above, ends, executor, changes))
                return false;

            // The credits' ways are the clocks'.
            if (!out_.in_.crpr)
                out_.crpr_ = nullptr;
            else if (clocks.ways)
                out_.crpr_ = Crpr::build(data_.clocks_ptr(), out_.in_.crpr_any_transition, executor);
            else if (out_.crpr_)
                out_.crpr_->rebind(data_.clocks_ptr());
            if (clocks.ways)
                std::ranges::fill(out_.exact_, unset);
            else if (out_.crpr_ || varied_)
                forget_exact(delays, arrivals, ends);
            for (std::size_t i = 0; i < out_.endpoints_.size(); ++i)
                out_.endpoints_[i].slack = out_.plain_[i];
            if (out_.crpr_ || varied_)
                refine(executor);
            changes.refined = refined_;
            if (!same_sdc)
                report_left_out();
            return true;
        }

    private:
        const le::Root &root_;
        Slacks &out_;
        const Arrivals &data_;
        const ClockArrivals &clocks_;
        const ClockNetwork &network_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        const sdc::CompiledSdc &sdc_;
        const bool varied_; // whether timing is statistical
        const bool skewed_; // ClockArrivals::skewed()

        ClocksApart apart_;
        // -cycle and -duty_cycle, by clock.
        std::vector<std::pair<double, double>> jitter_;
        struct Between
        {
            std::vector<std::uint8_t> from, to; // by 2 * clock + edge
            double value[2];
        };
        std::vector<Between> between_;
        std::set<std::pair<int, int>> unexpanded_;
        // What isn't checked, for STA-SRC-022.
        std::vector<std::string> left_out_;
        std::size_t clockless_latches_ = 0;

        std::size_t count() const { return network_.clocks().size(); }
        const Clock &clock(int c) const { return network_.clocks()[static_cast<std::size_t>(c)]; }
        std::string pin_name(VertexId v) const { return n_.pin_name(graph_.vertices()[v].pin); }

        void report(std::string_view id, util::Severity severity, const std::string &text) const { out_.said_.report(id, severity, text); }

        // Reads the constraints again; whether everything but output delays' values
        // is as before.
        Result<bool> same_constraints()
        {
            const auto data_checks = std::exchange(out_.data_checks_, {});
            const auto gate_checks = std::exchange(out_.gate_checks_, {});
            const auto pair_of = std::exchange(out_.pair_of_, {});
            const auto pairs = std::exchange(out_.pairs_, {});
            const auto clock_uncertainty = std::exchange(out_.clock_uncertainty_, {});
            const auto pin_uncertainty = std::exchange(out_.pin_uncertainty_, {});
            const auto pin_borrow = std::exchange(out_.pin_borrow_, {});
            const auto cell_borrow = std::exchange(out_.cell_borrow_, {});
            const auto clock_borrow = std::exchange(out_.clock_borrow_, {});
            out_.said_.clear();
            if (auto applied = check_applied(); !applied)
                return std::unexpected(applied.error());
            if (auto read = read_outputs(); !read)
                return std::unexpected(read.error());
            read_data_checks();
            read_gates();
            make_pairs();
            read_borrow_limits();
            for (VertexId v = 0; v < graph_.vertices().size(); ++v)
                need_pairs(v);
            report_unexpanded();
            const auto same_value = [](const Slacks::Value &a, const Slacks::Value &b) { return util::same_bits(a.v, b.v); };
            const auto same_pair = [](const Slacks::Pair &a, const Slacks::Pair &b)
            {
                return a.exceptions == b.exceptions && a.timed == b.timed && a.relation == b.relation && util::same_bits(a.between, b.between) &&
                       util::same_bits(a.jitter, b.jitter);
            };
            // Edges that never met, or don't any more, change nothing where neither
            // the arrivals nor the checks did.
            for (std::size_t i = 0; i < pair_of.size() && i < out_.pair_of_.size(); ++i)
                if (const std::uint32_t a = pair_of[i], b = out_.pair_of_[i]; a != graph::none && b != graph::none && !same_pair(pairs[a], out_.pairs_[b]))
                    return false;
            const auto same_check = [](const Slacks::DataCheck &a, const Slacks::DataCheck &b)
            {
                return a.to == b.to && a.from == b.from && a.clock == b.clock && a.mm == b.mm && a.from_rf == b.from_rf && util::same_bits(a.value, b.value);
            };
            const auto same_gate = [](const Slacks::GateCheck &a, const Slacks::GateCheck &b)
            {
                return a.enable == b.enable && a.clock_pin == b.clock_pin && a.clock == b.clock && a.opens == b.opens && util::same_bits(a.value, b.value);
            };
            return pair_of.size() == out_.pair_of_.size() && std::ranges::equal(data_checks, out_.data_checks_, same_check) &&
                   std::ranges::equal(gate_checks, out_.gate_checks_, same_gate) &&
                   std::ranges::equal(clock_uncertainty, out_.clock_uncertainty_, same_value) &&
                   std::ranges::equal(pin_uncertainty, out_.pin_uncertainty_, [&](const auto &a, const auto &b) { return std::ranges::equal(a, b, same_value); }) &&
                   pin_borrow == out_.pin_borrow_ && cell_borrow == out_.cell_borrow_ &&
                   std::ranges::equal(clock_borrow, out_.clock_borrow_, [](double a, double b) { return util::same_bits(a, b); });
        }

        // Vertices to work out again, by level.
        std::vector<std::vector<VertexId>> pending_;
        std::vector<std::uint8_t> queued_;
        // Vertices whose old required times say nothing about the new ones.
        std::vector<std::uint8_t> forced_;
        void start_queue()
        {
            pending_.assign(graph_.level_count(), {});
            queued_.assign(graph_.vertices().size(), 0);
        }
        void queue(VertexId v)
        {
            if (std::exchange(queued_[v], std::uint8_t(1)) == 0)
                pending_[graph_.level(v)].push_back(v);
        }

        static auto endpoint_key(const EndpointSlack &e) { return std::tuple(e.endpoint, e.mm, e.group); }

        // Works the queued vertices out, and those before them while something
        // changes. `ends`: the endpoints among them. False when they are more than
        // `full_above`, or an endpoint has checks in other groups than before.
        bool repropagate(std::size_t full_above, std::vector<VertexId> &ends, util::Executor *executor, SlackChanges &changes)
        {
            constexpr std::size_t grain = 64;
            for (std::uint32_t level = graph_.level_count(); level-- > 0;)
            {
                const std::vector<VertexId> vs = std::move(pending_[level]);
                if (vs.empty())
                    continue;
                if ((changes.worked_out += vs.size()) > full_above)
                    return false;
                struct Part
                {
                    std::vector<VertexId> changed, ends;
                    bool other_groups = false;
                };
                std::vector<Part> parts(util::Executor::chunk_count(vs.size(), grain));
                auto body = [&](std::size_t begin, std::size_t end)
                {
                    Part &part = parts[begin / grain];
                    std::vector<Slacks::Value> old, old_variance, old_third;
                    std::vector<EndpointSlack> endpoints;
                    for (std::size_t i = begin; i < end; ++i)
                    {
                        const VertexId v = vs[i];
                        const auto required = std::span(out_.required_).subspan(data_.first(v), data_.at(v).size());
                        old.assign(required.begin(), required.end());
                        std::ranges::fill(required, Slacks::Value{{{unset, unset}, {unset, unset}}});
                        const auto variance = varied_ ? std::span(out_.required_variance_).subspan(data_.first(v), required.size()) : std::span<Slacks::Value>();
                        old_variance.assign(variance.begin(), variance.end());
                        std::ranges::fill(variance, Slacks::Value{});
                        const auto third = skewed_ ? std::span(out_.required_third_).subspan(data_.first(v), required.size()) : std::span<Slacks::Value>();
                        old_third.assign(third.begin(), third.end());
                        std::ranges::fill(third, Slacks::Value{});
                        endpoints.clear();
                        vertex(v, endpoints);
                        const auto same = [](const Slacks::Value &a, const Slacks::Value &b) { return util::same_bits(a.v, b.v); };
                        if (forced_[v] || !std::ranges::equal(old, required, same) || !std::ranges::equal(old_variance, variance, same) || !std::ranges::equal(old_third, third, same))
                            part.changed.push_back(v);
                        std::ranges::sort(endpoints, {}, endpoint_key);
                        const auto here = std::ranges::equal_range(out_.endpoints_, v, {}, &EndpointSlack::endpoint);
                        if (!std::ranges::equal(here, endpoints, {}, endpoint_key, endpoint_key))
                        {
                            part.other_groups = true;
                            return;
                        }
                        const auto first = static_cast<std::size_t>(here.begin() - out_.endpoints_.begin());
                        for (std::size_t k = 0; k < endpoints.size(); ++k)
                            out_.plain_[first + k] = endpoints[k].slack;
                        if (!endpoints.empty())
                            part.ends.push_back(v);
                    }
                };
                if (executor && vs.size() > grain)
                    executor->parallel_for(vs.size(), grain, body);
                else
                    for (std::size_t begin = 0; begin < vs.size(); begin += grain)
                        body(begin, std::min(vs.size(), begin + grain));
                for (const Part &part : parts)
                {
                    if (part.other_groups)
                        return false;
                    ends.insert(ends.end(), part.ends.begin(), part.ends.end());
                    for (VertexId v : part.changed)
                        graph_.for_each_in(v,
                                           [&](EdgeId e)
                                           {
                                               if (passes_data(e))
                                                   queue(graph_.edges()[e].from);
                                           });
                }
            }
            return true;
        }

        bool passes_data(EdgeId e) const
        {
            const ClockEdge kind = network_.edge_kind(e);
            return kind == ClockEdge::combinational || kind == ClockEdge::preset_clear;
        }

        // An endpoint's slack without pessimism depends on every path to it, not
        // only on the worst: forgets it wherever a changed arc, arrival or check
        // leads to.
        void forget_exact(const delaycalc::DelayChanges &delays, const ArrivalChanges &arrivals, std::span<const VertexId> ends)
        {
            std::vector<std::uint8_t> seen(graph_.vertices().size(), 0);
            std::vector<VertexId> work;
            const auto reach = [&](VertexId v)
            {
                if (std::exchange(seen[v], std::uint8_t(1)) == 0)
                    work.push_back(v);
            };
            for (EdgeId e : delays.edges)
                reach(graph_.edges()[e].to);
            for (const auto &list : {std::span<const VertexId>(arrivals.vertices), std::span<const VertexId>(arrivals.ideal), ends})
                for (VertexId v : list)
                    reach(v);
            while (!work.empty())
            {
                const VertexId v = work.back();
                work.pop_back();
                graph_.for_each_out(v,
                                    [&](EdgeId e)
                                    {
                                        if (passes_data(e))
                                            reach(graph_.edges()[e].to);
                                    });
            }
            for (std::size_t i = 0; i < out_.endpoints_.size(); ++i)
                if (seen[out_.endpoints_[i].endpoint])
                    out_.exact_[i] = unset;
        }
        std::size_t refined_ = 0;

        template <typename Get, typename Fn>
        void each(le::ChangeKlass klass, Get get, Fn fn) const
        {
            for (const sdc::CompiledConstraint *c : sdc_.of(klass))
                if (const auto *d = get(c->index, c->generation))
                    fn(*c, *d);
        }

        // Constraints that change slack in a way STA doesn't have yet: the numbers
        // would be wrong.
        Result<void> check_applied()
        {
            const Exceptions &exceptions = data_.exceptions();
            // The commands refuse these names, but a file saved by an earlier
            // version can have them.
            std::vector<std::string> taken;
            for (const Clock &c : network_.clocks())
                if (model::is_auto_group(c.name))
                    taken.push_back("clock " + c.name);
            for (const std::string &group : exceptions.groups())
                if (model::is_auto_group(group))
                    taken.push_back("path group " + group);
            if (!taken.empty())
                return fail("STA-SDC-059", std::format("slack isn't worked out: STA keeps these names for its own path groups: {}", listed(taken)));
            std::string what = exceptions.unsupported();
            if (const std::string &derates = clocks_.derates().unsupported(); !derates.empty())
                what += (what.empty() ? "" : ", ") + derates;
            if (!what.empty())
                return fail("STA-SRC-019", std::format("slack isn't worked out: the mode has constraints STA doesn't apply yet, so it would be wrong: {}", what));
            if (!exceptions.ignored().empty())
                report("STA-SRC-027", util::Severity::warning,
                       std::format("no path starts or ends at some objects of {} timing exception(s), which are ignored: {}", exceptions.ignored().size(),
                                   listed(exceptions.ignored())));
            if (!exceptions.unresolved().empty())
                report("STA-SRC-011", util::Severity::warning,
                       std::format("{}: some of its objects are no longer in the design, or are hierarchical pins in -from or -to, joined to another pin of their block, or driven on both sides",
                                   listed(exceptions.unresolved())));
            return {};
        }

        Result<void> read_outputs()
        {
            for (const sdc::CompiledConstraint *c : sdc_.of(le::ChangeKlass::StaIoDelay))
            {
                const le::StaIoDelayData *d = root_.get_sta_io_delay(le::StaIoDelayId{c->index, c->generation});
                if (!d || !d->output)
                    continue;
                if (c->targets.unresolved)
                    report("STA-SRC-011", util::Severity::warning, std::format("{}: some of its objects are no longer in the design", io_delay_name(*d)));
                const auto found = io_clock(network_, *d);
                if (!found)
                    return std::unexpected(found.error());
                // A clock without edges was reported (STA-SRC-001...003, 008).
                if (*found >= 0 && !clock(*found).valid)
                    continue;
                Slacks::Output out{.vertex = graph::none, .clock = *found, .edge = d->clock_fall ? fall : rise};
                for (int mm : {early, late})
                {
                    out.reference[mm] = 0;
                    out.spread[mm] = {};
                    if (out.clock >= 0)
                    {
                        auto r = io_reference(clocks_, *d, out.clock, mm);
                        if (!r)
                            return std::unexpected(r.error());
                        out.reference[mm] = r->time;
                        out.spread[mm] = r->spread;
                    }
                    for (int rf : {rise, fall})
                        out.value.v[mm][rf] = applies(d->min_max, mm) && applies(d->rf, rf) ? d->value : unset;
                }
                for (Index pin : c->targets.pins)
                {
                    out.vertex = graph_.vertex(pin, false);
                    out_.outputs_.push_back(out);
                }
            }
            std::ranges::stable_sort(out_.outputs_, {}, &Slacks::Output::vertex);
            return {};
        }

        // set_data_check, for each pair of pins: of the same pair and transitions the
        // later command counts.
        void read_data_checks()
        {
            std::map<std::tuple<VertexId, VertexId, int, int, int>, std::array<double, 2>> all;
            each(le::ChangeKlass::StaDataCheck, [&](auto i, auto g) { return root_.get_sta_data_check(le::StaDataCheckId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaDataCheckData &d)
                 {
                     if (c.points.size() != 2)
                         return;
                     if (c.points[0].unresolved || c.points[1].unresolved)
                         report("STA-SRC-011", util::Severity::warning,
                                std::format("the data check from {} to {}: some of its objects are hierarchical, or no longer in the design", listed(d.from_objects), listed(d.to_objects)));
                     const int only = d.clock.empty() ? -1 : network_.clock(d.clock);
                     if (!d.clock.empty() && only < 0)
                     {
                         report("STA-SRC-011", util::Severity::warning,
                                std::format("the data check from {} to {} is left out: there is no clock {}", listed(d.from_objects), listed(d.to_objects), d.clock));
                         return;
                     }
                     for (const Index from : c.points[0].pins)
                         for (const Index to : c.points[1].pins)
                             for (int mm : {early, late})
                                 for (int from_rf : {rise, fall})
                                     for (int to_rf : {rise, fall})
                                         if (applies(d.setup_hold, mm) && applies(d.from_rf, from_rf) && applies(d.to_rf, to_rf))
                                             all.try_emplace({graph_.vertex(to, false), graph_.vertex(from, false), only, mm, from_rf}, std::array{unset, unset})
                                                 .first->second[static_cast<std::size_t>(to_rf)] = d.value;
                 });
            out_.data_related_.clear();
            for (const graph::CheckArc &arc : graph_.checks())
                if (arc.related != graph::none && against_data(arc))
                    out_.data_related_.push_back(arc.related);
            std::ranges::sort(out_.data_related_);
            for (const auto &[key, value] : all)
            {
                const auto &[to, from, only, mm, from_rf] = key;
                out_.data_checks_.push_back({to, from, only, mm, from_rf, {value[rise], value[fall]}});
            }
        }

        // set_clock_gating_check, and the margins and opening edge of each gate. The
        // first of these that has one counts: the enable pin, the clock pin, the
        // cell, the clock, the design. -high and -low on a clock or the design are for
        // the gates whose function doesn't say.
        void read_gates()
        {
            struct Setting
            {
                double value[2][2] = {{unset, unset}, {unset, unset}};
                std::string active;
            };
            std::unordered_map<Index, Setting> on_pins, on_cells;
            std::vector<Setting> on_clocks(count());
            Setting design;
            std::vector<std::string> ignored;
            std::unordered_set<Index> gate_pins, gate_cells;
            for (const ClockGate &g : network_.gates())
            {
                gate_pins.insert(graph_.vertices()[g.enable_pin].pin);
                gate_pins.insert(graph_.vertices()[g.clock_pin].pin);
                gate_cells.insert(g.instance);
            }
            each(le::ChangeKlass::StaClockGatingCheck, [&](auto i, auto g) { return root_.get_sta_clock_gating_check(le::StaClockGatingCheckId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaClockGatingCheckData &d)
                 {
                     const auto set = [&](Setting &into)
                     {
                         for (int mm : {early, late})
                             for (int rf : {rise, fall})
                                 if (const auto &value = mm == late ? d.setup : d.hold; value && applies(d.rf, rf))
                                     into.value[mm][rf] = *value;
                         if (!d.active.empty())
                             into.active = d.active;
                     };
                     if (c.targets.unresolved)
                         report("STA-SRC-011", util::Severity::warning,
                                std::format("the clock gating check on {}: some of its objects are hierarchical, or no longer in the design", listed(d.objects)));
                     // Without objects it is for the design; not when they are gone from it.
                     if (c.targets.design || (d.objects.empty() && d.clocks.empty() && d.pins.empty() && d.cells.empty()))
                         set(design);
                     for (const int k : indices(c.targets.clocks))
                         set(on_clocks[static_cast<std::size_t>(k)]);
                     for (const Index pin : c.targets.pins)
                         if (gate_pins.contains(pin))
                             set(on_pins[pin]);
                         else
                             ignored.push_back(n_.pin_name(pin));
                     for (const Index cell : c.targets.instances)
                         if (gate_cells.contains(cell))
                             set(on_cells[cell]);
                         else
                             ignored.push_back(n_.instances()[cell].name);
                 });
            if (!ignored.empty())
                report("STA-SRC-030", util::Severity::warning,
                       std::format("set_clock_gating_check is ignored on what isn't a cell where data gates a clock, or its enable or clock pin: {}", listed(ignored)));
            unclear_gates_.clear();
            for (const ClockGate &g : network_.gates())
            {
                bool unclear = false;
                for (const ClockNetwork::At &at : network_.at(g.clock_pin))
                {
                    const auto find = [](const auto &map, Index i)
                    {
                        const auto it = map.find(i);
                        return it == map.end() ? nullptr : &it->second;
                    };
                    const Setting *const settings[] = {find(on_pins, graph_.vertices()[g.enable_pin].pin), find(on_pins, graph_.vertices()[g.clock_pin].pin),
                                                       find(on_cells, g.instance), &on_clocks[static_cast<std::size_t>(at.clock)], &design};
                    constexpr std::size_t own = 3; // on the gate itself
                    Slacks::GateCheck out{g.enable_pin, g.clock_pin, at.clock, -1, {{0, 0}, {0, 0}}};
                    std::string active;
                    for (std::size_t i = 0; i < std::size(settings); ++i)
                    {
                        if (i == own && active.empty() && g.active != ClockGate::Active::unknown)
                            active = g.active == ClockGate::Active::high ? "high" : "low";
                        if (settings[i] && active.empty())
                            active = settings[i]->active;
                    }
                    if (active.empty())
                    {
                        unclear = true;
                        continue;
                    }
                    out.opens = active == "high" ? rise : fall;
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                            for (const Setting *s : settings)
                                if (s && is_set(s->value[mm][rf]))
                                {
                                    out.value[mm][rf] = s->value[mm][rf];
                                    break;
                                }
                    // (A cell's other outputs may gate the clock with the same pins.)
                    const auto same = [&](const Slacks::GateCheck &x) { return x.clock_pin == out.clock_pin && x.clock == out.clock && x.opens == out.opens; };
                    auto others = out_.gate_checks_ | std::views::reverse | std::views::take_while([&](const Slacks::GateCheck &x) { return x.enable == out.enable; });
                    if (std::ranges::none_of(others, same))
                        out_.gate_checks_.push_back(out);
                }
                if (unclear)
                    unclear_gates_.push_back(g.enable_pin);
            }
        }
        std::vector<VertexId> unclear_gates_; // their enables

        // Whether a library's check is against data.
        bool against_data(const graph::CheckArc &arc) const
        {
            const auto type = type_of(n_.instances()[arc.instance].shape->arcs[static_cast<std::size_t>(arc.arc)].timing_type, late);
            return type && type->data();
        }

        std::vector<int> indices(const std::vector<std::string> &names) const { return clock_indices(network_, names); }

        void make_pairs()
        {
            const std::size_t n = count();
            out_.pair_of_.assign(4 * (n + 1) * (n + 1), graph::none);
            apart_ = ClocksApart(root_, network_);
            jitter_.assign(n, {0, 0});
            out_.clock_uncertainty_.assign(n, {{{unset, unset}, {unset, unset}}});
            out_.pin_uncertainty_.resize(n);

            each(le::ChangeKlass::StaClockJitter, [&](auto i, auto g) { return root_.get_sta_clock_jitter(le::StaClockJitterId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaClockJitterData &d)
                 {
                     for (int k : indices(c.targets.clocks))
                     {
                         auto &[cycle, duty] = jitter_[static_cast<std::size_t>(k)];
                         cycle = d.cycle.value_or(cycle);
                         duty = d.duty_cycle.value_or(duty);
                     }
                 });
            read_uncertainty();
        }

        void read_uncertainty()
        {
            // Set on a pin, by vertex.
            std::map<VertexId, Slacks::Value> on_pins;
            each(le::ChangeKlass::StaClockUncertainty, [&](auto i, auto g) { return root_.get_sta_clock_uncertainty(le::StaClockUncertaintyId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaClockUncertaintyData &d)
                 {
                     auto set = [&](Slacks::Value &into)
                     {
                         for (int mm : {early, late})
                             for (int edge : {rise, fall})
                                 if (applies(d.setup_hold, mm) && applies(d.rf, edge))
                                     into.v[mm][edge] = d.value;
                     };
                     if (!d.from_clocks.empty() || !d.to_clocks.empty())
                     {
                         Between b{std::vector<std::uint8_t>(2 * count()), std::vector<std::uint8_t>(2 * count()), {unset, unset}};
                         for (int edge : {rise, fall})
                         {
                             for (int k : indices(d.from_clocks))
                                 b.from[2 * static_cast<std::size_t>(k) + static_cast<std::size_t>(edge)] = applies(d.from_rf, edge);
                             for (int k : indices(d.to_clocks))
                                 b.to[2 * static_cast<std::size_t>(k) + static_cast<std::size_t>(edge)] = applies(d.to_rf, edge) && applies(d.rf, edge);
                         }
                         for (int mm : {early, late})
                             if (applies(d.setup_hold, mm))
                                 b.value[mm] = d.value;
                         between_.push_back(std::move(b));
                         return;
                     }
                     for (int k : indices(c.targets.clocks))
                         set(out_.clock_uncertainty_[static_cast<std::size_t>(k)]);
                     if (c.targets.unresolved)
                         report("STA-SRC-011", util::Severity::warning,
                                std::format("the clock uncertainty on {}: some of its objects are no longer in the design", listed(d.objects)));
                     for (Index pin : c.targets.pins)
                     {
                         const VertexId v = graph_.vertex(pin, false), driver = graph_.vertex(pin, true);
                         if (network_.at(v).empty() && network_.at(driver).empty())
                             report("STA-SRC-023", util::Severity::warning,
                                    std::format("set_clock_uncertainty on {} is ignored: no clock gets there", n_.pin_name(pin)));
                         for (VertexId at : {v, driver})
                             set(on_pins.try_emplace(at, Slacks::Value{{{unset, unset}, {unset, unset}}}).first->second);
                     }
                 });
            if (on_pins.empty())
                return;
            // From the pin on, along each clock's network; the largest where ways meet.
            for (int k = 0; k < static_cast<int>(count()); ++k)
            {
                const auto points = network_.points(k);
                std::vector<Slacks::Value> &values = out_.pin_uncertainty_[static_cast<std::size_t>(k)];
                values.assign(points.size(), {{{unset, unset}, {unset, unset}}});
                for (std::size_t i = 0; i < points.size(); ++i)
                {
                    if (!points[i].source)
                        graph_.for_each_in(points[i].vertex,
                                           [&](EdgeId e)
                                           {
                                               const int from = network_.point(k, graph_.edges()[e].from);
                                               if (from < 0 || network_.edge_kind(e) != ClockEdge::combinational)
                                                   return;
                                               for (int mm : {early, late})
                                                   for (int edge : {rise, fall})
                                                       if (const double v = values[static_cast<std::size_t>(from)].v[mm][edge];
                                                           is_set(v) && !(values[i].v[mm][edge] >= v))
                                                           values[i].v[mm][edge] = v;
                                           });
                    if (const auto it = on_pins.find(points[i].vertex); it != on_pins.end())
                        for (int mm : {early, late})
                            for (int edge : {rise, fall})
                                if (is_set(it->second.v[mm][edge]))
                                    values[i].v[mm][edge] = it->second.v[mm][edge];
                }
            }
        }

        // Works a pair out the first time two edges meet; whether it is timed.
        bool need(int from, int from_edge, int to, int to_edge)
        {
            std::uint32_t &at = out_.pair_of_[out_.pair_index(from, from_edge, to, to_edge)];
            if (at != graph::none)
                return out_.pairs_[at].timed;
            at = static_cast<std::uint32_t>(out_.pairs_.size());
            Slacks::Pair &pair = out_.pairs_.emplace_back();
            pair.timed = from < 0 || to < 0 || !apart_(from, to);
            if (!pair.timed)
                return false;
            pair.exceptions = data_.exceptions().between(from, from_edge, to, to_edge);
            if (from < 0 || to < 0)
                return true;
            pair.relation = relate(train(clock(from), from_edge), train(clock(to), to_edge), {}, out_.in_.edge_limit);
            if (!pair.relation.expanded)
                unexpanded_.insert(std::minmax(from, to));
            for (const Between &b : between_)
                if (b.from[2 * static_cast<std::size_t>(from) + static_cast<std::size_t>(from_edge)] &&
                    b.to[2 * static_cast<std::size_t>(to) + static_cast<std::size_t>(to_edge)])
                    for (int mm : {early, late})
                        if (is_set(b.value[mm]))
                            pair.between[mm] = b.value[mm];
            if (from == to)
            {
                const auto &[cycle, duty] = jitter_[static_cast<std::size_t>(from)];
                pair.jitter[early] = pair.jitter[late] = from_edge == to_edge ? cycle : duty;
            }
            return true;
        }

        void need_pairs(VertexId v)
        {
            const auto arrivals = data_.at(v);
            if (arrivals.empty())
                return;
            const bool delays = data_.exceptions().has_delays();
            auto capture = [&](int to, int edge)
            {
                for (const Arrival &a : arrivals)
                    if (const Tag tag = Arrivals::tag(a.tag); tag.clock >= 0 || delays)
                        need(tag.clock, tag.edge, to, edge);
            };
            if (delays)
                capture(-1, 0);
            for (std::uint32_t c : graph_.checks_at(v))
                if (const VertexId related = graph_.checks()[c].related; related != graph::none)
                    for (const ClockNetwork::At &at : network_.at(related))
                        if (clock(at.clock).valid)
                            for (int edge : {rise, fall})
                                capture(at.clock, edge);
            const auto reference = [&](VertexId from, int only)
            {
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        out_.each_reference(from, only, mm, rf, [&](int clock, int edge, double, const Spread &) { capture(clock, edge); });
            };
            for (std::uint32_t c : graph_.checks_at(v))
                if (const graph::CheckArc &arc = graph_.checks()[c]; arc.related != graph::none && against_data(arc))
                    reference(arc.related, -1);
            for (auto it = std::ranges::lower_bound(out_.data_checks_, v, {}, &Slacks::DataCheck::to); it != out_.data_checks_.end() && it->to == v; ++it)
                reference(it->from, it->clock);
            for (auto it = std::ranges::lower_bound(out_.gate_checks_, v, {}, &Slacks::GateCheck::enable); it != out_.gate_checks_.end() && it->enable == v; ++it)
                if (clock(it->clock).valid)
                    for (int edge : {rise, fall})
                        capture(it->clock, edge);
            for (auto it = std::ranges::lower_bound(out_.outputs_, v, {}, &Slacks::Output::vertex); it != out_.outputs_.end() && it->vertex == v; ++it)
                if (it->clock >= 0)
                    capture(it->clock, it->edge);
        }

        void report_unexpanded() const
        {
            std::vector<std::string> names;
            for (const auto &[a, b] : unexpanded_)
                names.push_back(std::format("{} and {}", clock(a).name, clock(b).name));
            if (!names.empty())
                report("STA-SRC-021", util::Severity::warning,
                       std::format("the periods of {} have no common multiple within {} edges (clock_lcm_limit): each is timed from the launch edges of "
                                   "one period to the nearest capture edges, which may not be the closest ones",
                                   listed(names), out_.in_.edge_limit));
        }

        // set_max_time_borrow. A later command wins on the same object.
        void read_borrow_limits()
        {
            out_.clock_borrow_.assign(count(), unset);
            std::vector<std::string> ignored;
            each(le::ChangeKlass::StaMaxTimeBorrow, [&](auto i, auto g) { return root_.get_sta_max_time_borrow(le::StaMaxTimeBorrowId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaMaxTimeBorrowData &d)
                 {
                     if (c.targets.unresolved)
                         report("STA-SRC-011", util::Severity::warning,
                                std::format("the borrowing limit on {}: some of its objects are no longer in the design", listed(d.objects)));
                     for (int k : clock_indices(network_, c.targets.clocks))
                         out_.clock_borrow_[static_cast<std::size_t>(k)] = d.value;
                     for (Index pin : c.targets.pins)
                         if (!limit_at(pin, d.value, out_.pin_borrow_))
                             ignored.push_back(n_.pin_name(pin));
                     for (Index i : c.targets.instances)
                     {
                         const netlist::FlatInstance &instance = n_.instances()[i];
                         bool latch = false;
                         for (Index pin = instance.first_pin; pin < instance.first_pin + instance.pin_count; ++pin)
                             latch |= limit_at(pin, d.value, out_.cell_borrow_);
                         if (!latch)
                             ignored.push_back(instance.name);
                     }
                 });
            if (!ignored.empty())
                report("STA-SRC-029", util::Severity::warning,
                       std::format("set_max_time_borrow is ignored on what isn't a latch that opens and closes, or its data or enable pin: {}", listed(ignored)));
        }

        // Whether `pin` is a latch's data or enable pin.
        bool limit_at(Index pin, double value, std::unordered_map<VertexId, double> &limits)
        {
            const VertexId v = graph_.vertex(pin, false);
            if (data_.latch_enables(v).empty() && !latch_enable_pins().contains(v))
                return false;
            limits[v] = value;
            return true;
        }
        std::optional<std::unordered_set<VertexId>> enable_pins_;
        const std::unordered_set<VertexId> &latch_enable_pins()
        {
            if (!enable_pins_)
            {
                enable_pins_.emplace();
                for (VertexId v = 0; v < graph_.vertices().size(); ++v)
                    for (const LatchEnable &enable : data_.latch_enables(v))
                        enable_pins_->insert(enable.pin);
            }
            return *enable_pins_;
        }

        // Latches whose enable has neither a clock nor a constant: nothing times them.
        void count_clockless_latches()
        {
            for (EdgeId e = 0; e < graph_.edges().size(); ++e)
            {
                const graph::Edge &edge = graph_.edges()[e];
                if (edge.removed || !edge.latch_d_q || network_.arcs_ptr()->disabled(e) ||
                    std::ranges::none_of(data_.at(edge.from), [](const Arrival &a) { return Arrivals::tag(a.tag).clock >= 0; }))
                    continue;
                clockless_latches_ += std::ranges::none_of(latch_enables(graph_, e),
                                                           [&](const LatchEnable &enable)
                                                           {
                                                               return network_.arcs_ptr()->value(enable.pin) ||
                                                                      std::ranges::any_of(network_.at(enable.pin), [&](const auto &at) { return clock(at.clock).valid; });
                                                           });
            }
        }

        void propagate(util::Executor *executor)
        {
            out_.required_.assign(data_.size(), {{{unset, unset}, {unset, unset}}});
            out_.required_variance_.assign(varied_ ? data_.size() : 0, {});
            out_.required_third_.assign(skewed_ ? data_.size() : 0, {});
            constexpr std::size_t grain = 64;
            for (std::uint32_t level = graph_.level_count(); level-- > 0;)
            {
                const auto vs = graph_.level_vertices(level);
                std::vector<std::vector<EndpointSlack>> parts(util::Executor::chunk_count(vs.size(), grain));
                auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t i = begin; i < end; ++i)
                        vertex(vs[i], parts[i / grain]);
                };
                if (executor && vs.size() > grain)
                    executor->parallel_for(vs.size(), grain, body);
                else
                    body(0, vs.size());
                for (const auto &part : parts)
                    out_.endpoints_.insert(out_.endpoints_.end(), part.begin(), part.end());
            }
            std::ranges::sort(out_.endpoints_, {}, [](const EndpointSlack &e) { return std::tuple(e.endpoint, e.mm, e.group); });
        }

        void vertex(VertexId v, std::vector<EndpointSlack> &endpoints)
        {
            if (varied_)
                vertex<true>(v, endpoints);
            else
                vertex<false>(v, endpoints);
        }
        // `varied`: varied_, which the loops over every arrival don't have to ask.
        template <bool varied>
        void vertex(VertexId v, std::vector<EndpointSlack> &endpoints)
        {
            const auto arrivals = data_.at(v);
            if (arrivals.empty())
                return;
            Slacks::Value *required = out_.required_.data() + data_.first(v);
            // Before a place's required time is: it tells whether there is one yet.
            const auto raise = [&](std::size_t i, int mm, int rf, const Spread &spread)
            {
                const std::size_t place = data_.first(v) + i;
                const Spread now = is_set(required[i].v[mm][rf]) ? worst(out_.required_spread(place, mm, rf), spread) : spread;
                out_.required_variance_[place].v[mm][rf] = now.variance;
                if (skewed_)
                    out_.required_third_[place].v[mm][rf] = now.third;
            };
            const std::size_t first = endpoints.size();
            out_.each_check(v,
                            [&](std::size_t i, const Check &check)
                            {
                                if constexpr (varied)
                                    raise(i, check.mm, check.rf, check.clock_spread + check.value_spread);
                                tighten(required[i].v[check.mm][check.rf], check.required, check.mm);
                                auto it = std::find_if(endpoints.begin() + static_cast<std::ptrdiff_t>(first), endpoints.end(),
                                                       [&](const EndpointSlack &e) { return e.mm == check.mm && e.group == check.group; });
                                if (it == endpoints.end())
                                    endpoints.push_back({v, check.mm, check.group, check.slack()});
                                else
                                    it->slack = std::min(it->slack, check.slack());
                            });
            graph_.for_each_out(v,
                                [&](EdgeId e)
                                {
                                    const VertexId to = graph_.edges()[e].to;
                                    const ClockEdge kind = network_.edge_kind(e);
                                    if ((kind != ClockEdge::combinational && kind != ClockEdge::preset_clear) || data_.defines_clock(to))
                                        return;
                                    const Cases *ideal = data_.ideal_latency(to);
                                    for (std::size_t i = 0; i < arrivals.size(); ++i)
                                        for (int out : {rise, fall})
                                        {
                                            const TagId tag = data_.next(arrivals[i].tag, to, out);
                                            const Arrival *next = tag == no_tag ? nullptr : data_.find(to, tag);
                                            if (!next)
                                                continue;
                                            const std::size_t place = data_.first(to) + static_cast<std::size_t>(next - data_.at(to).data());
                                            const Slacks::Value &there = out_.required_[place];
                                            for (int mm : {early, late})
                                                for (int in : {rise, fall})
                                                    if (is_set(arrivals[i].v[mm][in]))
                                                    {
                                                        const double here = there.v[mm][out] - clocks_.data_delay(e, mm, in, out) - (ideal ? (*ideal)[mm][out] : 0.0);
                                                        if constexpr (varied)
                                                            if (is_set(here))
                                                                raise(i, mm, in, out_.required_spread(place, mm, out) + clocks_.data_spread(e, mm, in, out));
                                                        tighten(required[i].v[mm][in], here, mm);
                                                    }
                                        }
                                });
        }

        void report_left_out()
        {
            count_clockless_latches();
            std::set<std::pair<VertexId, VertexId>> unmet;
            for (const Slacks::DataCheck &c : out_.data_checks_)
            {
                bool met = false;
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        out_.each_reference(c.from, c.clock, mm, rf, [&](int, int, double, const Spread &) { met = true; });
                if (!met || std::ranges::none_of(data_.at(c.to), [](const Arrival &a) { return Arrivals::tag(a.tag).clock >= 0; }))
                    unmet.emplace(c.to, c.from);
            }
            if (!unmet.empty())
                left_out_.push_back(std::format("data checks between pins without data from a clock ({})", unmet.size()));
            const auto unclear = std::ranges::count_if(unclear_gates_, [&](VertexId v)
                                                       { return std::ranges::any_of(data_.at(v), [](const Arrival &a) { return Arrivals::tag(a.tag).clock >= 0; }); });
            if (unclear)
                left_out_.push_back(std::format("clock gating by cells whose function doesn't say when, without -high or -low ({})", unclear));
            // Those a set_max_delay or set_min_delay doesn't time.
            std::set<VertexId> clockless;
            for (const Slacks::Output &o : out_.outputs_)
                if (o.clock < 0 && !std::ranges::binary_search(out_.endpoints_, o.vertex, {}, &EndpointSlack::endpoint))
                    clockless.insert(o.vertex);
            if (const std::size_t clockless_outputs = clockless.size())
                left_out_.push_back(std::format("output delays without a clock ({})", clockless_outputs));
            if (clockless_latches_)
                left_out_.push_back(std::format("latches no clock gets to ({})", clockless_latches_));
            if (!left_out_.empty())
            {
                std::string text;
                for (const std::string &what : left_out_)
                    text += (text.empty() ? "" : ", ") + what;
                report("STA-SRC-022", util::Severity::warning, std::format("the slack leaves out: {}", text));
            }
        }

        void make_exact(std::size_t i) const
        {
            bool bound = false;
            out_.exact_[i] = varied_ ? exact_varied(out_.endpoints_[i], bound) : exact(out_.endpoints_[i]);
            out_.bound_[i] = bound;
        }

        // Takes clock reconvergence pessimism, and the bound statistical timing
        // starts from, out of the endpoints' slacks: of those
        // below the threshold, and then of the next worst of each group until
        // its worst can't change.
        void refine(util::Executor *executor)
        {
            std::vector<EndpointSlack> &all = out_.endpoints_;
            std::vector<std::size_t> below;
            std::map<std::pair<int, int>, std::vector<std::size_t>> above;
            std::map<std::pair<int, int>, double> worst;
            for (std::size_t i = 0; i < all.size(); ++i)
                if (all[i].slack < out_.in_.crpr_threshold)
                    below.push_back(i);
                else
                    above[{all[i].mm, all[i].group}].push_back(i);
            auto body = [&](std::size_t begin, std::size_t end)
            {
                for (std::size_t i = begin; i < end; ++i)
                    make_exact(below[i]);
            };
            // Those known from before are only looked up.
            const auto known = std::ranges::stable_partition(below, [&](std::size_t i) { return !is_set(out_.exact_[i]); });
            const std::vector<std::size_t> kept(known.begin(), known.end());
            below.erase(known.begin(), known.end());
            refined_ += below.size();
            constexpr std::size_t grain = 8;
            if (executor && below.size() > grain)
                executor->parallel_for(below.size(), grain, body);
            else
                body(0, below.size());
            for (const std::size_t i : below)
                all[i].slack = out_.exact_[i];
            for (const std::size_t i : kept)
                all[i].slack = out_.exact_[i];
            below.insert(below.end(), kept.begin(), kept.end());
            for (const std::size_t i : below)
            {
                const auto it = worst.try_emplace({all[i].mm, all[i].group}, all[i].slack).first;
                it->second = std::min(it->second, all[i].slack);
            }
            for (auto &[key, list] : above)
            {
                double &least = worst.try_emplace(key, std::numeric_limits<double>::infinity()).first->second;
                const auto later = [&](std::size_t a, std::size_t b) { return std::pair(all[a].slack, a) > std::pair(all[b].slack, b); };
                std::ranges::make_heap(list, later);
                while (!list.empty() && all[list.front()].slack < least)
                {
                    std::ranges::pop_heap(list, later);
                    const std::size_t i = list.back();
                    EndpointSlack &e = all[i];
                    list.pop_back();
                    if (!is_set(out_.exact_[i]))
                    {
                        make_exact(i);
                        ++refined_;
                    }
                    e.slack = out_.exact_[i];
                    least = std::min(least, e.slack);
                }
            }
        }

        // The worst slack of an endpoint's paths, each with its own credit. Goes back
        // from the endpoint by ways in the order of their slack without credit, so
        // each arrival is passed once and it stops where nothing worse can come.
        double exact(const EndpointSlack &e) const
        {
            struct Entry
            {
                double slack;
                std::uint64_t arrival; // 2 * its place in the list of every arrival + its transition
                VertexId v;
                std::uint32_t capture;
                bool operator>(const Entry &o) const { return std::tie(slack, capture, arrival) > std::tie(o.slack, o.capture, o.arrival); }
            };
            using Key = std::tuple<int, int, VertexId, int, bool, double>;
            std::vector<std::pair<Key, Slacks::Credits>> captures;
            std::priority_queue<Entry, std::vector<Entry>, std::greater<>> next;
            double worst = std::numeric_limits<double>::infinity();
            const auto place = [&](VertexId v, const Arrival *a, int rf)
            { return 2 * (data_.first(v) + static_cast<std::uint64_t>(a - data_.at(v).data())) + static_cast<std::uint64_t>(rf); };
            out_.each_check(e.endpoint,
                            [&](std::size_t i, const Check &c)
                            {
                                if (c.mm != e.mm || c.group != e.group)
                                    return;
                                const Key key{c.clock, c.clock_edge, c.no_latency ? graph::none : c.clock_vertex, c.clock_rf, c.same_edge, c.most_credit};
                                auto it = std::ranges::find(captures, key, &std::pair<Key, Slacks::Credits>::first);
                                if (it == captures.end())
                                    it = captures.emplace(it, key, Slacks::Credits(out_, c));
                                if (it->second.any())
                                    next.push({c.slack(), place(e.endpoint, &data_.at(e.endpoint)[i], c.rf), e.endpoint, static_cast<std::uint32_t>(it - captures.begin())});
                                else
                                    worst = std::min(worst, c.slack());
                            });
            std::vector<std::unordered_set<std::uint64_t>> passed(captures.size());
            while (!next.empty() && next.top().slack < worst)
            {
                const Entry here = next.top();
                next.pop();
                if (!passed[here.capture].insert(here.arrival).second)
                    continue;
                const Arrival &a = data_.at(here.v)[here.arrival / 2 - data_.first(here.v)];
                const int rf = static_cast<int>(here.arrival % 2);
                const Cases *ideal = data_.ideal_latency(here.v);
                data_.for_each_fanin(here.v,
                                     [&](const Fanin &f)
                                     {
                                         if (f.tag != a.tag)
                                             return;
                                         const double slack = here.slack + std::abs(a.v[f.mm][rf] - (f.before + f.delay + (ideal ? (*ideal)[f.mm][rf] : 0.0)));
                                         if (!(slack < worst))
                                             return;
                                         if (f.kind == Fanin::Kind::data)
                                             next.push({slack, place(f.from, data_.find(f.from, f.from_tag), f.from_rf), f.from, here.capture});
                                         else
                                             worst = std::min(worst, slack + captures[here.capture].second.of(f).time);
                                     },
                                     e.mm, rf);
            }
            return worst;
        }

        // The same with statistical timing. What a way from a pin to the endpoint
        // takes off the slack isn't a sum, so ways are followed apart unless one is
        // the worse for whatever comes before it: with a tighter required time and more
        // of both parts of the spread. The arrival's bound says how bad the rest can get.
        double exact_varied(const EndpointSlack &e, bool &bound) const
        {
            constexpr std::size_t most_labels = 20000;
            struct Label
            {
                double slack; // none that goes on from here is worse
                std::uint32_t capture;
                VertexId v;
                TagId tag;
                int rf;
                double required; // the mean, at `v`
                Spread spread;   // from `v` on, with the check's and its clock's
                bool operator>(const Label &o) const
                {
                    return std::tie(slack, capture, v, tag, rf, required, spread.variance, spread.third) >
                           std::tie(o.slack, o.capture, o.v, o.tag, o.rf, o.required, o.spread.variance, o.spread.third);
                }
            };
            const double sigmas = clocks_.sigmas();
            const auto total = [&](double required, double arrival, const Spread &spread) { return (e.mm == late ? required - arrival : arrival - required) - margin(sigmas, spread); };
            using Key = std::tuple<int, int, VertexId, int, bool, double>;
            std::vector<std::pair<Key, Slacks::Credits>> captures;
            std::priority_queue<Label, std::vector<Label>, std::greater<>> next;
            double worst = std::numeric_limits<double>::infinity();
            // Of the ways to one arrival, those no other is as bad as.
            struct Way
            {
                double required;
                Spread spread;
            };
            std::map<std::tuple<std::uint32_t, VertexId, TagId, int>, std::vector<Way>> kept;
            std::size_t labels = 0;
            const auto add = [&](std::uint32_t capture, VertexId v, const Arrival &a, int rf, double required, const Spread &spread)
            {
                const double slack = total(required, a.v[e.mm][rf], spread + data_.spread(a, e.mm, rf));
                if (!(slack < worst))
                    return;
                std::vector<Way> &ways = kept[{capture, v, a.tag, rf}];
                const auto covers = [&](const Way &x, const Way &y)
                { return (e.mm == late ? x.required <= y.required : x.required >= y.required) && x.spread.variance >= y.spread.variance && x.spread.third >= y.spread.third; };
                const Way way{required, spread};
                if (std::ranges::any_of(ways, [&](const Way &x) { return covers(x, way); }))
                    return;
                std::erase_if(ways, [&](const Way &x) { return covers(way, x); });
                ways.push_back(way);
                next.push({slack, capture, v, a.tag, rf, required, spread});
                ++labels;
            };
            out_.each_check(e.endpoint,
                            [&](std::size_t i, const Check &c)
                            {
                                if (c.mm != e.mm || c.group != e.group)
                                    return;
                                const Key key{c.clock, c.clock_edge, c.no_latency ? graph::none : c.clock_vertex, c.clock_rf, c.same_edge, c.most_credit};
                                auto it = std::ranges::find(captures, key, &std::pair<Key, Slacks::Credits>::first);
                                if (it == captures.end())
                                    it = captures.emplace(it, key, Slacks::Credits(out_, c));
                                add(static_cast<std::uint32_t>(it - captures.begin()), e.endpoint, data_.at(e.endpoint)[i], c.rf, c.required, c.clock_spread + c.value_spread);
                            });
            while (!next.empty() && next.top().slack < worst)
            {
                const Label here = next.top();
                if (labels > most_labels)
                {
                    bound = true;
                    return here.slack;
                }
                next.pop();
                // (Another way may have covered it since.)
                const std::vector<Way> &ways = kept[{here.capture, here.v, here.tag, here.rf}];
                if (std::ranges::none_of(ways, [&](const Way &x) { return x.required == here.required && x.spread == here.spread; }))
                    continue;
                const Cases *ideal = data_.ideal_latency(here.v);
                data_.for_each_fanin(here.v,
                                     [&](const Fanin &f)
                                     {
                                         if (f.tag != here.tag)
                                             return;
                                         const double required = here.required - f.delay - (ideal ? (*ideal)[f.mm][here.rf] : 0.0);
                                         const Spread spread = here.spread + f.spread;
                                         if (f.kind == Fanin::Kind::data)
                                         {
                                             if (const Arrival *from = data_.find(f.from, f.from_tag); from && is_set(from->v[f.mm][f.from_rf]))
                                                 add(here.capture, f.from, *from, f.from_rf, required, spread);
                                             return;
                                         }
                                         const Slacks::Credit credit = captures[here.capture].second.of(f);
                                         worst = std::min(worst, total(required, f.before, spread + f.before_spread - credit.spread) + credit.time);
                                     },
                                     e.mm, here.rf);
            }
            return worst;
        }
    };

    Result<std::shared_ptr<const Slacks>> Slacks::run(const le::Root &root, SlackInputs inputs, util::Executor *executor, util::MessageLog *messages)
    {
        auto out = std::make_shared<Slacks>();
        out->in_ = std::move(inputs);
        out->network_ = out->in_.arrivals->clocks().network_ptr();
        const auto done = SlackBuilder(root, *out).run(executor);
        out->said_.send(messages);
        if (!done)
            return std::unexpected(done.error());
        out->report_bounds(messages);
        out->report_exact_checks(messages);
        return out;
    }

    void Slacks::release(const std::shared_ptr<const Slacks> &result)
    {
        if (Slacks *own = util::sole_owner(result))
        {
            own->in_.arrivals.reset();
            // (Shared with the copy an update once made of this result, if any.)
            if (own->crpr_ && own->crpr_.use_count() == 1)
                own->crpr_->rebind(nullptr);
        }
    }

    Result<std::shared_ptr<const Slacks>> Slacks::update(const le::Root &root, std::shared_ptr<const Slacks> previous, SlackInputs inputs,
                                                         const delaycalc::DelayChanges &delays, const ClockChanges &clocks, const ArrivalChanges &arrivals,
                                                         std::size_t full_above, util::Executor *executor, util::MessageLog *messages, SlackChanges &changes)
    {
        changes = {};
        // Whatever arrivals and cells it had.
        const auto same_inputs = [](SlackInputs a, const SlackInputs &b)
        {
            a.arrivals = b.arrivals;
            for (int mm : {early, late})
                a.binding[mm] = b.binding[mm];
            return a == b;
        };
        std::vector<Index> swapped;
        const auto same_arcs = [&](const SlackInputs &a, const SlackInputs &b)
        {
            for (int mm : {early, late})
                if (a.binding[mm] != b.binding[mm])
                {
                    const auto leaves = graph::rebound_leaves(*a.binding[mm], *b.binding[mm], delays.graph);
                    if (!leaves)
                        return false;
                    swapped.insert(swapped.end(), leaves->begin(), leaves->end());
                }
            return true;
        };
        if (previous && !delays.full && !clocks.full && !arrivals.full && previous->network_->same_content(inputs.arrivals->clocks().network()) &&
            same_inputs(previous->in_, inputs) && same_arcs(previous->in_, inputs))
        {
            std::shared_ptr<Slacks> out = util::reuse(std::move(previous));
            // Not changed under another result that has it too.
            if (out->crpr_ && out->crpr_.use_count() != 1)
                out->crpr_ = std::make_shared<Crpr>(*out->crpr_);
            out->in_ = inputs;
            const auto before = std::exchange(out->network_, inputs.arrivals->clocks().network_ptr());
            const auto done = SlackBuilder(root, *out).update(*before, swapped, delays, clocks, arrivals, full_above, executor, changes);
            if (!done || *done)
                out->said_.send(messages);
            if (!done)
                return std::unexpected(done.error());
            if (*done)
            {
                out->report_bounds(messages);
                return out;
            }
        }
        changes = {.full = true, .worked_out = inputs.arrivals->graph().vertices().size(), .refined = 0};
        return run(root, std::move(inputs), executor, messages);
    }

    bool Slacks::lacks_variation(std::uint32_t c) const
    {
        const ClockNetwork &network = in_.arrivals->clocks().network();
        const graph::CheckArc &arc = network.graph().checks()[c];
        const bool moments = in_.arrivals->clocks().skewed();
        if (in_.arrivals->clocks().sigmas() == 0 || arc.related == graph::none || network.arcs_ptr()->check_disabled(c))
            return false;
        for (const int mm : {early, late})
        {
            const graph::CornerBinding &binding = *in_.binding[mm];
            if (!(mm == late ? in_.setup : in_.hold) || binding.check_arc(c) < 0)
                continue;
            const le::liberty::CompiledArc &timing = binding.cells[arc.instance]->arcs[static_cast<std::size_t>(binding.check_arc(c))];
            const auto type = type_of(timing.timing_type, mm);
            if (!type || type->mm() != mm)
                continue;
            for (const auto kind : {le::LibertyTableKind::RISE_CONSTRAINT, le::LibertyTableKind::FALL_CONSTRAINT})
                if (timing.table(kind) && !timing.variation(kind, le::LibertyTableStatistic::SIGMA, mm == late) &&
                    !(moments && timing.variation(kind, le::LibertyTableStatistic::STD_DEV, mm == late)))
                    return true;
        }
        return false;
    }

    void Slacks::report_exact_checks(util::MessageLog *messages) const
    {
        if (!messages || in_.arrivals->clocks().sigmas() == 0)
            return;
        const graph::TimingGraph &graph = in_.arrivals->graph();
        std::size_t count = 0;
        VertexId first = graph::none;
        for (std::uint32_t c = 0; c < graph.checks().size(); ++c)
            if (lacks_variation(c) && count++ == 0)
                first = graph.checks()[c].constrained;
        if (count)
            messages->report("STA-VAR-013", util::Severity::warning,
                             std::format("the libraries don't say how {} setup, hold, recovery or removal time(s) vary (first at {}): they count as exact", count,
                                         graph.netlist().pin_name(graph.vertices()[first].pin)));
    }

    void Slacks::report_bounds(util::MessageLog *messages) const
    {
        // (Not those known from before that weren't needed.)
        std::size_t count = 0;
        VertexId first = graph::none;
        for (std::size_t i = 0; i < endpoints_.size(); ++i)
            if (bound_[i] && util::same_bits(endpoints_[i].slack, exact_[i]) && count++ == 0)
                first = endpoints_[i].endpoint;
        if (count && messages)
            messages->report("STA-VAR-006", util::Severity::warning,
                             std::format("the worst slack at {} endpoint(s) (first {}) may be better than it says: too many paths there have a different "
                                         "variation to follow them all",
                                         count, arrivals().graph().netlist().pin_name(arrivals().graph().vertices()[first].pin)));
    }

    Slacks::Credits::Credits(const Slacks &slacks, const Check &check)
    {
        // Only between two clock pins, and not where their latency doesn't count.
        if (!slacks.crpr_ || check.clock < 0 || check.clock_vertex == graph::none || check.no_latency || check.most_credit <= 0)
            return;
        crpr_ = slacks.crpr_.get();
        late_ = check.mm == late;
        same_edge_ = check.same_edge;
        most_ = check.most_credit;
        // (Not where a limit counts from a latch's opening edge, which is another.)
        varied_ = check.sigmas != 0 && !is_set(check.borrow_limit);
        const int point = slacks.arrivals().clocks().network().point(check.clock, check.clock_vertex);
        crpr_->way({check.clock, point, check.clock_edge, check.clock_rf}, 1 - check.mm, capture_);
    }

    Slacks::Credit Slacks::Credits::of(const Fanin &start)
    {
        if (!crpr_ || start.kind != Fanin::Kind::launch)
            return {};
        const Tag tag = Arrivals::tag(start.tag);
        crpr_->way({tag.clock, start.point, tag.edge, start.from_rf}, start.mm, launch_);
        const Crpr::Way &late_way = late_ ? launch_ : capture_, &early_way = late_ ? capture_ : launch_;
        return {std::min(most_, crpr_->credit(late_way, early_way, same_edge_)), varied_ ? crpr_->shared_spread(late_way, early_way) : Spread{}};
    }

    double Slacks::borrow_limit(VertexId data, VertexId enable, int clock) const
    {
        for (const auto *limits : {&pin_borrow_, &cell_borrow_})
        {
            double out = unset;
            for (VertexId v : {data, enable})
                if (const auto it = limits->find(v); it != limits->end())
                    tighten(out, it->second, late);
            if (is_set(out))
                return out;
        }
        return clock_borrow_[static_cast<std::size_t>(clock)];
    }

    double Slacks::slack_of(VertexId v, std::size_t i, int mm, int rf) const
    {
        const Arrival &arrival = in_.arrivals->at(v)[i];
        const double r = required(v, i, mm, rf), a = arrival.v[mm][rf];
        const double s = mm == late ? r - a : a - r;
        return required_variance_.empty() ? s
                                          : s - margin(in_.arrivals->clocks().sigmas(), in_.arrivals->spread(arrival, mm, rf) + required_spread(in_.arrivals->first(v) + i, mm, rf));
    }

    double Slacks::slack(VertexId v, int mm, int rf) const
    {
        double worst = unset;
        for (std::size_t i = 0; i < in_.arrivals->at(v).size(); ++i)
            if (const double s = slack_of(v, i, mm, rf); is_set(s) && !(worst <= s))
                worst = s;
        return worst;
    }

    double Slacks::slack(VertexId v, int mm) const
    {
        const double r = slack(v, mm, rise), f = slack(v, mm, fall);
        return !is_set(r) || f < r ? f : r;
    }

    SlackSummary Slacks::summary(int mm, int group) const
    {
        SlackSummary out;
        for (std::size_t i = 0; i < endpoints_.size();)
        {
            const VertexId v = endpoints_[i].endpoint;
            std::optional<double> worst;
            for (; i < endpoints_.size() && endpoints_[i].endpoint == v; ++i)
                if (const EndpointSlack &e = endpoints_[i]; e.mm == mm && (group < 0 || e.group == group))
                    worst = std::min(worst.value_or(e.slack), e.slack);
            if (worst)
                out.add(*worst);
        }
        return out;
    }

    std::vector<SlackSummary> Slacks::summaries(int mm) const
    {
        std::vector<SlackSummary> out(static_cast<std::size_t>(group_count()));
        for (const EndpointSlack &e : endpoints_)
            if (e.mm == mm)
                out[static_cast<std::size_t>(e.group)].add(e.slack);
        return out;
    }

    std::string Slacks::group_name(int group) const
    {
        if (group == async_group())
            return std::string(model::auto_async);
        if (group == clock_gating_group())
            return std::string(model::auto_clock_gating);
        if (group == default_group())
            return std::string(model::auto_default);
        if (group > default_group())
            return in_.arrivals->exceptions().groups()[static_cast<std::size_t>(group - default_group() - 1)];
        return in_.arrivals->clocks().network().clocks()[static_cast<std::size_t>(group)].name;
    }

    void Slacks::for_each_check(VertexId v, const std::function<void(const Check &)> &fn) const
    {
        each_check(v, [&](std::size_t, const Check &check) { fn(check); });
    }
}
