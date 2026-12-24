#include "search/slacks.hpp"

#include "model/path_groups.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <tuple>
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
            int mm() const { return kind == CheckKind::setup || kind == CheckKind::recovery ? late : early; }
        };
        std::optional<Type> type_of(le::LibertyTimingType type)
        {
            using T = le::LibertyTimingType;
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
            default:
                return std::nullopt;
            }
        }

        EdgeTrain train(const Clock &clock, int edge) { return {clock.waveform, edge, clock.period}; }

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
            double arrival;
            double value[2]; // by the data's transition, derated; NaN: no such check
            double derate[2] = {1, 1};
        };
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
        for (std::uint32_t c : graph.checks_at(v))
        {
            const graph::CheckArc &arc = graph.checks()[c];
            if (arc.related == graph::none || network.arcs_ptr()->check_disabled(c))
                continue;
            for (int mm : {early, late})
            {
                const graph::CornerBinding &binding = *in_.binding[mm];
                if (!(mm == late ? in_.setup : in_.hold) || binding.check_arcs[c] < 0)
                    continue;
                const liberty::CompiledCell &cell = *binding.cells[arc.instance];
                const liberty::CompiledArc &timing = cell.arcs[static_cast<std::size_t>(binding.check_arcs[c])];
                const auto type = type_of(timing.timing_type);
                if (!type || type->mm() != mm)
                    continue;
                Capture out{.kind = type->kind, .mm = mm, .check = c, .vertex = arc.related, .rf = type->clock_rf};
                // The capturing clock's edge is early for setup, late for hold; so is its slew.
                const int clock_mm = 1 - mm;
                const delaycalc::Thresholds thresholds = delaycalc::Thresholds::of(binding.libraries[arc.instance]);
                for (int rf : {rise, fall})
                {
                    const liberty::CompiledTable *table =
                        timing.table(rf == rise ? le::LibertyTableKind::RISE_CONSTRAINT : le::LibertyTableKind::FALL_CONSTRAINT);
                    out.value[rf] = table ? delaycalc::lookup(*table, {.related_transition = thresholds.to_table(delays.slew(arc.related, clock_mm, out.rf), out.rf),
                                                                       .constrained_transition = thresholds.to_table(delays.slew(v, mm, rf), rf)})
                                                .value
                                          : unset;
                    out.derate[rf] = clocks.derates().check_factor(arc.instance, mm, rf);
                    out.value[rf] *= out.derate[rf];
                }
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
                    fn(out);
                }
                for (const ClockNetwork::At &at : network.at(arc.related))
                {
                    out.clock = at.clock;
                    out.point = at.point;
                    out.group = group_of(at.clock);
                    for (int edge : {rise, fall})
                    {
                        out.edge = edge;
                        // NaN too for a clock with no waveform.
                        out.arrival = clocks.arrival(at.clock, at.point, clock_mm, edge, out.rf);
                        if (is_set(out.arrival))
                            fn(out);
                    }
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
                               .value = {it->value.v[mm][rise], it->value.v[mm][fall]}});
            }
        for (int mm : {early, late})
            if (port && (mm == late ? in_.setup : in_.hold) && delayed(mm))
                fn(Capture{.kind = CheckKind::output, .mm = mm, .clock = -1, .edge = 0, .group = default_group(), .arrival = 0, .value = {bare[mm][rise], bare[mm][fall]}});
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
        each_capture(v,
                     [&](const Capture &c)
                     {
                         const int mm = c.mm;
                         for (std::size_t i = 0; i < arrivals.size(); ++i)
                         {
                             const Tag tag = Arrivals::tag(arrivals[i].tag);
                             const bool clocked = tag.clock >= 0 && c.clock >= 0;
                             if (!clocked && !exceptions.has_delays(mm))
                                 continue;
                             const Pair &pair = pairs_[pair_of_[pair_index(tag.clock, tag.edge, c.clock, c.edge)]];
                             if (!pair.timed)
                                 continue;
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
                                     effect = exceptions.effect(in_.arrivals->state(arrivals[i].tag), pair.exceptions, tag.clock, tag.edge, c.clock, c.edge, v, rf, mm);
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
                                 const bool same = mm == early && !effect.delay && clocked && tag.clock == c.clock && tag.edge == c.edge &&
                                                   std::abs(r.hold) < 1e-6 * period(tag.clock);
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
                                           .check = c.check,
                                           .group = effect.group >= 0 ? effect.group : c.group,
                                           .launch_edge = launch_edge,
                                           .relation = mm == late ? r.setup : r.hold,
                                           .clock_arrival = no_latency ? 0.0 : c.arrival,
                                           .uncertainty = uncertainty + (same ? 0.0 : pair.jitter[mm]),
                                           .value = c.value[rf],
                                           .derate = c.derate[rf],
                                           .arrival = arrivals[i].v[mm][rf],
                                           .same_edge = same_edge,
                                           .no_latency = no_latency};
                                 if (effect.delay)
                                     out.delay = effect.delay->id;
                                 out.required = out.relation + out.clock_arrival;
                                 // An output delay is the time needed outside: before the edge
                                 // for setup, and (negative for a hold time) for hold.
                                 if (mm == late)
                                     out.required -= out.value + out.uncertainty;
                                 else
                                     out.required += (c.kind == CheckKind::output ? -out.value : out.value) + out.uncertainty;
                                 fn(i, out);
                             }
                         }
                     });
    }

    class SlackBuilder
    {
    public:
        SlackBuilder(const le::Root &root, util::MessageLog *messages, Slacks &out)
            : root_(root), messages_(messages), out_(out), data_(*out.in_.arrivals), clocks_(data_.clocks()), network_(clocks_.network()), graph_(network_.graph()),
              n_(graph_.netlist()), sdc_(*network_.sdc_ptr())
        {
        }

        Result<void> run(util::Executor *executor)
        {
            if (auto applied = check_applied(); !applied)
                return applied;
            if (auto read = read_outputs(); !read)
                return read;
            make_pairs();
            if (auto latches = check_latches(); !latches)
                return latches;
            for (VertexId v = 0; v < graph_.vertices().size(); ++v)
                need_pairs(v);
            report_unexpanded();
            propagate(executor);
            if (out_.in_.crpr && (out_.crpr_ = Crpr::build(data_.clocks_ptr(), out_.in_.crpr_any_transition, executor)))
                refine(executor);
            report_left_out();
            return {};
        }

    private:
        const le::Root &root_;
        util::MessageLog *messages_;
        Slacks &out_;
        const Arrivals &data_;
        const ClockArrivals &clocks_;
        const ClockNetwork &network_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        const sdc::CompiledSdc &sdc_;

        // By [clock][clock]: set_clock_groups keeps them apart.
        std::vector<std::uint8_t> apart_;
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

        void report(std::string_view id, util::Severity severity, const std::string &text) const
        {
            if (messages_)
                messages_->report(id, severity, text);
        }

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
                    if (out.clock >= 0)
                    {
                        auto r = io_reference(clocks_, *d, out.clock, mm);
                        if (!r)
                            return std::unexpected(r.error());
                        out.reference[mm] = *r;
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

        std::vector<int> indices(const std::vector<std::string> &names) const
        {
            std::vector<int> out;
            for (const std::string &name : names)
                if (const int c = network_.clock(name); c >= 0)
                    out.push_back(c);
            return out;
        }

        void make_pairs()
        {
            const std::size_t n = count();
            out_.pair_of_.assign(4 * (n + 1) * (n + 1), graph::none);
            apart_.assign(n * n, 0);
            jitter_.assign(n, {0, 0});
            out_.clock_uncertainty_.assign(n, {{{unset, unset}, {unset, unset}}});
            out_.pin_uncertainty_.resize(n);

            each(le::ChangeKlass::StaClockGroups, [&](auto i, auto g) { return root_.get_sta_clock_groups(le::StaClockGroupsId{i, g}); },
                 [&](const sdc::CompiledConstraint &, const le::StaClockGroupsData &d)
                 {
                     if (d.allow_paths)
                         return;
                     std::vector<std::vector<int>> groups;
                     for (const std::string &text : d.groups)
                         if (const auto names = util::split_tcl_list(text))
                             groups.push_back(indices(*names));
                     if (d.groups.size() == 1 && groups.size() == 1)
                     {
                         // Alone, against every other clock.
                         std::vector<int> rest;
                         for (int c = 0; c < static_cast<int>(n); ++c)
                             if (std::ranges::find(groups[0], c) == groups[0].end())
                                 rest.push_back(c);
                         groups.push_back(std::move(rest));
                     }
                     for (std::size_t a = 0; a < groups.size(); ++a)
                         for (std::size_t b = 0; b < groups.size(); ++b)
                             if (a != b)
                                 for (int x : groups[a])
                                     for (int y : groups[b])
                                         if (x != y)
                                             apart_[static_cast<std::size_t>(x) * n + static_cast<std::size_t>(y)] = 1;
                 });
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
            pair.timed = from < 0 || to < 0 || !apart_[static_cast<std::size_t>(from) * count() + static_cast<std::size_t>(to)];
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

        // A latch passes data on while it is open (STA-064 times that). Until
        // then slack is only right when data waits for the latch to open.
        Result<void> check_latches()
        {
            std::vector<std::string> open;
            for (EdgeId e = 0; e < graph_.edges().size(); ++e)
            {
                const graph::Edge &edge = graph_.edges()[e];
                if (edge.removed || !edge.latch_d_q || network_.arcs_ptr()->disabled(e) ||
                    std::ranges::none_of(data_.at(edge.from), [](const Arrival &a) { return Arrivals::tag(a.tag).clock >= 0; }))
                    continue;
                bool clocked = false, passes = false, closed = false;
                graph_.for_each_in(edge.to,
                                   [&](EdgeId enable)
                                   {
                                       if (enable == e || clock_edge(graph_, enable) != ClockEdge::sequential)
                                           return;
                                       const delaycalc::Transitions t = clock_transitions(graph_, graph_.edges()[enable]);
                                       const int opening = t.has[rise][rise] || t.has[rise][fall] ? rise : fall;
                                       const VertexId pin = graph_.edges()[enable].from;
                                       if (const auto constant = network_.arcs_ptr()->value(pin))
                                       {
                                           (*constant == (opening == rise) ? passes : closed) = true;
                                           return;
                                       }
                                       for (const ClockNetwork::At &at : network_.at(pin))
                                       {
                                           if (!clock(at.clock).valid)
                                               continue;
                                           clocked = true;
                                           passes = passes || (out_.in_.setup && borrows(e, at, opening));
                                       }
                                   });
                if (passes)
                    open.push_back(pin_name(edge.from));
                else
                    clockless_latches_ += !clocked && !closed;
            }
            if (open.empty())
                return {};
            std::ranges::sort(open);
            const auto rest = std::ranges::unique(open);
            open.erase(rest.begin(), rest.end());
            return fail("STA-SRC-020", std::format("slack isn't worked out: data goes on through {} latch(es) while they are open, which STA doesn't time yet: {}",
                                                   open.size(), listed(open)));
        }

        // Whether data gets through an open latch later than the latch's opening
        // would launch it.
        bool borrows(EdgeId e, const ClockNetwork::At &at, int opening)
        {
            const graph::Edge &edge = graph_.edges()[e];
            const ClockPoint &point = network_.points(at.clock)[static_cast<std::size_t>(at.point)];
            const Cases *ideal = data_.ideal_latency(edge.to);
            const Clock &c = clock(at.clock);
            // The output when the enable opens it, whatever exceptions say of it.
            auto launched = [&](int opens, int o)
            {
                double worst = unset;
                graph_.for_each_in(edge.to,
                                   [&](EdgeId enable)
                                   {
                                       if (graph_.edges()[enable].from != point.vertex || network_.edge_kind(enable) != ClockEdge::sequential)
                                           return;
                                       const double t = clocks_.arrival(at.clock, at.point, late, opens, opening) + clocks_.data_delay(enable, late, opening, o) +
                                                        (ideal ? (*ideal)[late][o] : 0.0);
                                       if (is_set(t) && !(worst >= t))
                                           worst = t;
                                   });
                return worst;
            };
            for (const Arrival &a : data_.at(edge.from))
            {
                const Tag tag = Arrivals::tag(a.tag);
                if (tag.clock < 0 || tag.no_latency)
                    continue;
                for (int closes : {rise, fall})
                {
                    if (!point.reaches(closes, 1 - opening) || !need(tag.clock, tag.edge, at.clock, closes))
                        continue;
                    for (int opens : {rise, fall})
                    {
                        // One edge makes both only through a pulse generator.
                        if (!point.reaches(opens, opening) || (opens == closes && point.reaches(1 - closes, opening)))
                            continue;
                        const EdgeTrain from = train(clock(tag.clock), tag.edge);
                        const double opened = opens == closes ? relate(from, train(c, closes), {}, out_.in_.edge_limit).setup
                                                              : opening_relation(from, train(c, closes), train(c, opens), out_.in_.edge_limit);
                        for (int i : {rise, fall})
                        {
                            // A multicycle gives the data other edges.
                            double later = 0;
                            if (const Exceptions &exceptions = data_.exceptions(); !exceptions.empty())
                            {
                                const auto &between = out_.pairs_[out_.pair_of_[out_.pair_index(tag.clock, tag.edge, at.clock, closes)]].exceptions;
                                const Effect effect = exceptions.effect(data_.state(a.tag), between, tag.clock, tag.edge, at.clock, closes, edge.from, i, late);
                                later = moved({}, effect.multicycle, clock(tag.clock).period, c.period).setup;
                            }
                            for (int o : {rise, fall})
                            {
                                const double through = a.v[late][i] + clocks_.data_delay(e, late, i, o) + (ideal ? (*ideal)[late][o] : 0.0) - opened - later;
                                if (is_set(through) && !(through <= launched(opens, o)))
                                    return true;
                            }
                        }
                    }
                }
            }
            return false;
        }

        void propagate(util::Executor *executor)
        {
            out_.required_.assign(data_.size(), {{{unset, unset}, {unset, unset}}});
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
            const auto arrivals = data_.at(v);
            if (arrivals.empty())
                return;
            Slacks::Value *required = out_.required_.data() + data_.first(v);
            const std::size_t first = endpoints.size();
            out_.each_check(v,
                            [&](std::size_t i, const Check &check)
                            {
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
                                            const Slacks::Value &there = out_.required_[data_.first(to) + static_cast<std::size_t>(next - data_.at(to).data())];
                                            for (int mm : {early, late})
                                                for (int in : {rise, fall})
                                                    if (is_set(arrivals[i].v[mm][in]))
                                                        tighten(required[i].v[mm][in],
                                                                there.v[mm][out] - clocks_.data_delay(e, mm, in, out) - (ideal ? (*ideal)[mm][out] : 0.0), mm);
                                        }
                                });
        }

        void report_left_out()
        {
            auto constraints = [&](le::ChangeKlass klass, std::string_view name)
            {
                if (const std::size_t n = sdc_.of(klass).size())
                    left_out_.push_back(std::format("{} ({})", name, n));
            };
            constraints(le::ChangeKlass::StaDataCheck, "set_data_check");
            constraints(le::ChangeKlass::StaClockGatingCheck, "set_clock_gating_check");
            constraints(le::ChangeKlass::StaMinPulseWidth, "set_min_pulse_width");
            if (!network_.gates().empty())
                left_out_.push_back(std::format("clock gating by plain cells ({})", network_.gates().size()));
            std::size_t others = 0;
            for (std::uint32_t c = 0; c < graph_.checks().size(); ++c)
            {
                const graph::CheckArc &arc = graph_.checks()[c];
                const graph::CornerBinding &binding = *out_.in_.binding[late];
                if (arc.related == graph::none || binding.check_arcs[c] < 0 || network_.arcs_ptr()->check_disabled(c))
                    continue;
                const auto type = binding.cells[arc.instance]->arcs[static_cast<std::size_t>(binding.check_arcs[c])].timing_type;
                others += !type_of(type) && type != le::LibertyTimingType::MIN_PULSE_WIDTH && type != le::LibertyTimingType::MINIMUM_PERIOD;
            }
            if (others)
                left_out_.push_back(std::format("library skew, no-change and non-sequential checks ({})", others));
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
                report("STA-SRC-022", util::Severity::warning, std::format("the slack leaves out what STA doesn't check yet: {}", text));
            }
        }

        // Takes clock reconvergence pessimism out of the endpoints' slacks: of those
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
                    all[below[i]].slack = exact(all[below[i]]);
            };
            constexpr std::size_t grain = 8;
            if (executor && below.size() > grain)
                executor->parallel_for(below.size(), grain, body);
            else
                body(0, below.size());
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
                    EndpointSlack &e = all[list.back()];
                    list.pop_back();
                    e.slack = exact(e);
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
            using Key = std::tuple<int, int, VertexId, int, bool>;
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
                                const Key key{c.clock, c.clock_edge, c.no_latency ? graph::none : c.clock_vertex, c.clock_rf, c.same_edge};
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
                                             worst = std::min(worst, slack + captures[here.capture].second.of(f));
                                     },
                                     e.mm, rf);
            }
            return worst;
        }
    };

    Result<std::shared_ptr<const Slacks>> Slacks::run(const le::Root &root, SlackInputs inputs, util::Executor *executor, util::MessageLog *messages)
    {
        auto out = std::make_shared<Slacks>();
        out->in_ = std::move(inputs);
        if (auto done = SlackBuilder(root, messages, *out).run(executor); !done)
            return std::unexpected(done.error());
        return out;
    }

    Slacks::Credits::Credits(const Slacks &slacks, const Check &check)
    {
        // Only between two clock pins, and not where their latency doesn't count.
        if (!slacks.crpr_ || check.clock < 0 || check.clock_vertex == graph::none || check.no_latency)
            return;
        crpr_ = slacks.crpr_.get();
        late_ = check.mm == late;
        same_edge_ = check.same_edge;
        const int point = slacks.arrivals().clocks().network().point(check.clock, check.clock_vertex);
        crpr_->way({check.clock, point, check.clock_edge, check.clock_rf}, 1 - check.mm, capture_);
    }

    double Slacks::Credits::of(const Fanin &start)
    {
        if (!crpr_ || start.kind != Fanin::Kind::launch)
            return 0;
        const Tag tag = Arrivals::tag(start.tag);
        crpr_->way({tag.clock, start.point, tag.edge, start.from_rf}, start.mm, launch_);
        return late_ ? crpr_->credit(launch_, capture_, same_edge_) : crpr_->credit(capture_, launch_, same_edge_);
    }

    double Slacks::slack(VertexId v, int mm, int rf) const
    {
        const auto arrivals = in_.arrivals->at(v);
        double worst = unset;
        for (std::size_t i = 0; i < arrivals.size(); ++i)
        {
            const double r = required(v, i, mm, rf), a = arrivals[i].v[mm][rf];
            if (const double s = mm == late ? r - a : a - r; is_set(s) && !(worst <= s))
                worst = s;
        }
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
            if (!worst)
                continue;
            ++out.endpoints;
            out.worst = std::min(out.worst, *worst);
            if (*worst < 0)
            {
                ++out.violations;
                out.total_negative += *worst;
            }
        }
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
