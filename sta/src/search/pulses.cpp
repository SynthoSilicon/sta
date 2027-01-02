#include "search/pulses.hpp"

#include "delaycalc/nldm.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <unordered_map>

namespace sta::search
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::fall;
        using delaycalc::late;
        using delaycalc::rise;
        using graph::VertexId;
        using netlist::Index;

        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        bool is_set(double x) { return x == x; }
        std::size_t at(PulseKind kind) { return static_cast<std::size_t>(kind); }

        using Minimums = std::array<double, pulse_kinds>;
        constexpr Minimums nothing{unset, unset, unset, unset};

        // The longest minimum seen so far.
        struct Longest
        {
            double limit = unset;
            PulseSource source{};
            std::uint32_t on = netlist::none;

            void add(double value, PulseSource from, std::uint32_t object = netlist::none)
            {
                if (!is_set(value) || (is_set(limit) && value <= limit))
                    return;
                limit = value;
                source = from;
                on = object;
            }
        };

        class PulseChecker
        {
        public:
            PulseChecker(const le::Root &root, const Slacks &slacks, std::uint8_t kinds, bool passing, util::Executor *executor, util::MessageLog *messages)
                : root_(root), in_(slacks.inputs()), clocks_(slacks.arrivals().clocks()), network_(clocks_.network()), delays_(*clocks_.delays_ptr()),
                  graph_(network_.graph()), n_(graph_.netlist()), kinds_(kinds), passing_(passing), executor_(executor)
            {
                read_libraries();
                read_clock_pins();
                read_constraints(messages);
                // The two edges of a pulse are never the same transition, at any pin
                // they share, so there is only what `any_transition` gives back.
                if (in_.crpr)
                    crpr_ = Crpr::build(slacks.arrivals().clocks_ptr(), true, executor);
                // Those of a skew can be.
                if (in_.crpr && (kinds & pulse_bit(PulseKind::skew)) && has_skews())
                    skew_crpr_ = in_.crpr_any_transition ? crpr_ : Crpr::build(slacks.arrivals().clocks_ptr(), false, executor);
            }

            PulseChecks run()
            {
                PulseChecks out;
                const std::size_t pins = n_.pins().size(), grain = 2048;
                out.checked.assign(pins, 0);
                out.unchecked.assign(pins, 0);
                out.limited.assign(pins, 0);
                out.worst.fill(std::numeric_limits<double>::infinity());
                struct Part
                {
                    std::vector<PulseCheck> checks;
                    std::array<double, pulse_kinds> worst;
                };
                std::vector<Part> parts((pins + grain - 1) / grain);
                const auto body = [&](std::size_t begin, std::size_t end)
                {
                    Crpr::Way opens, closes;
                    std::vector<PulseCheck> here;
                    for (std::size_t k = begin; k < end; ++k)
                    {
                        parts[k].worst.fill(std::numeric_limits<double>::infinity());
                        for (std::size_t pin = k * grain; pin < std::min(pins, (k + 1) * grain); ++pin)
                        {
                            here.clear();
                            check(static_cast<Index>(pin), out.checked[pin], out.unchecked[pin], out.limited[pin], here, opens, closes);
                            for (const PulseCheck &c : here)
                            {
                                double &worst = parts[k].worst[at(c.kind)];
                                worst = std::min(worst, c.slack());
                                if (passing_ || c.slack() < 0)
                                    parts[k].checks.push_back(c);
                            }
                        }
                    }
                };
                if (executor_)
                    executor_->parallel_for(parts.size(), 1, body);
                else
                    body(0, parts.size());
                for (const Part &part : parts)
                {
                    out.checks.insert(out.checks.end(), part.checks.begin(), part.checks.end());
                    for (std::size_t k = 0; k < pulse_kinds; ++k)
                        out.worst[k] = std::min(out.worst[k], part.worst[k]);
                }
                return out;
            }

        private:
            const le::Root &root_;
            const SlackInputs &in_;
            const ClockArrivals &clocks_;
            const ClockNetwork &network_;
            const delaycalc::DelayCalc &delays_;
            const graph::TimingGraph &graph_;
            const netlist::FlatNetlist &n_;
            std::uint8_t kinds_;
            bool passing_;
            util::Executor *executor_;
            std::shared_ptr<const Crpr> crpr_, skew_crpr_;

            // The pins' own attributes, of the cells that have any.
            std::unordered_map<const le::liberty::CompiledCell *, std::vector<Minimums>> cells_;
            Minimums design_ = nothing;
            std::vector<Minimums> on_clocks_;
            std::unordered_map<Index, Minimums> on_pins_, on_cells_;
            struct Jitter
            {
                double cycle = 0;
                double duty = 0;
            };
            std::vector<Jitter> jitter_;

            // By pin: whether its cell uses it as a clock.
            std::vector<std::uint8_t> clock_pins_;

            void read_clock_pins()
            {
                clock_pins_.assign(n_.pins().size(), 0);
                for (const graph::CheckArc &check : graph_.checks())
                {
                    if (check.related == graph::none || check.related == check.constrained)
                        continue;
                    using T = le::LibertyTimingType;
                    const T type = n_.instances()[check.instance].shape->arcs[static_cast<std::size_t>(check.arc)].timing_type;
                    if (type != T::NON_SEQ_SETUP_RISING && type != T::NON_SEQ_SETUP_FALLING && type != T::NON_SEQ_HOLD_RISING && type != T::NON_SEQ_HOLD_FALLING)
                        clock_pins_[graph_.vertices()[check.related].pin] = 1;
                }
            }
            bool clock_pin(Index pin) const
            {
                const netlist::FlatPin &p = n_.pins()[pin];
                const le::liberty::CompiledCell *cell = p.is_port() ? nullptr : n_.instances()[p.instance].shape;
                return clock_pins_[pin] || (cell && p.lib_pin >= 0 && cell->pins[static_cast<std::size_t>(p.lib_pin)].is_clock);
            }

            void read_libraries()
            {
                for (int mm : {early, late})
                    for (const le::liberty::CompiledCell *cell : in_.binding[mm]->cells)
                    {
                        if (!cell)
                            continue;
                        const auto [found, added] = cells_.try_emplace(cell);
                        if (!added)
                            continue;
                        const auto &made = in_.binding[mm]->interpolated;
                        const delaycalc::InterpolatedCell *between = made ? made->find(cell) : nullptr;
                        std::vector<Minimums> pins(cell->pins.size(), nothing);
                        bool any = false;
                        const auto read = [&](Minimums &into, le::LibertyPinId pin)
                        {
                            const le::LibertyPinData *data = root_.get_liberty_pin(pin);
                            if (!data)
                                return;
                            const Minimums own = {data->min_pulse_width_high.value_or(unset), data->min_pulse_width_low.value_or(unset), data->min_period.value_or(unset), unset};
                            for (std::size_t k = 0; k < own.size(); ++k)
                                if (is_set(own[k]) && !(into[k] >= own[k]))
                                    into[k] = own[k];
                            any = any || std::ranges::any_of(into, is_set);
                        };
                        for (std::size_t i = 0; i < pins.size(); ++i)
                        {
                            read(pins[i], cell->pins[i].id);
                            // An interpolated cell has the longer of its two libraries'.
                            if (between)
                                read(pins[i], between->above().pins[static_cast<std::size_t>(between->above().pin(cell->pins[i].name))].id);
                        }
                        if (any)
                            found->second = std::move(pins);
                    }
            }

            template <typename Get, typename Fn>
            void each(le::ChangeKlass klass, Get get, Fn fn) const
            {
                for (const sdc::CompiledConstraint *c : network_.sdc_ptr()->of(klass))
                    if (const auto *d = get(c->index, c->generation))
                        fn(*c, *d);
            }

            void read_constraints(util::MessageLog *messages)
            {
                on_clocks_.assign(network_.clocks().size(), nothing);
                jitter_.resize(network_.clocks().size());
                std::size_t lost = 0;
                // On one object the later command counts.
                each(le::ChangeKlass::StaMinPulseWidth, [&](auto i, auto g) { return root_.get_sta_min_pulse_width(le::StaMinPulseWidthId{i, g}); },
                     [&](const sdc::CompiledConstraint &c, const le::StaMinPulseWidthData &d)
                     {
                         const auto set = [&](Minimums &into)
                         {
                             if (d.level != "low")
                                 into[at(PulseKind::high)] = d.value;
                             if (d.level != "high")
                                 into[at(PulseKind::low)] = d.value;
                         };
                         lost += c.targets.unresolved;
                         // Without objects it is for the design; not when they are gone from it.
                         if (c.targets.design || (d.objects.empty() && d.clocks.empty() && d.pins.empty() && d.cells.empty()))
                             set(design_);
                         for (const std::string &name : c.targets.clocks)
                             if (const int clock = network_.clock(name); clock >= 0)
                                 set(on_clocks_[static_cast<std::size_t>(clock)]);
                         for (const Index pin : c.targets.pins)
                             set(on_pins_.try_emplace(pin, nothing).first->second);
                         for (const Index cell : c.targets.instances)
                             set(on_cells_.try_emplace(cell, nothing).first->second);
                     });
                if (lost && messages)
                    messages->report("STA-SRC-011", util::Severity::warning,
                                     std::format("{} set_min_pulse_width command(s): some of their objects are hierarchical, or no longer in the design, and get no minimum", lost));
                each(le::ChangeKlass::StaClockJitter, [&](auto i, auto g) { return root_.get_sta_clock_jitter(le::StaClockJitterId{i, g}); },
                     [&](const sdc::CompiledConstraint &c, const le::StaClockJitterData &d)
                     {
                         for (const std::string &name : c.targets.clocks)
                             if (const int clock = network_.clock(name); clock >= 0)
                             {
                                 Jitter &j = jitter_[static_cast<std::size_t>(clock)];
                                 j.cycle = d.cycle.value_or(j.cycle);
                                 j.duty = d.duty_cycle.value_or(j.duty);
                             }
                     });
            }

            // What a pin's cell asks for, by its attributes and its timing groups,
            // in the early and the late library.
            Minimums library(Index pin, VertexId v) const
            {
                Minimums out = nothing;
                const auto add = [&](PulseKind kind, double value)
                {
                    double &into = out[at(kind)];
                    if (is_set(value) && !(into >= value))
                        into = value;
                };
                const netlist::FlatPin &p = n_.pins()[pin];
                if (p.is_port())
                    return out;
                for (int mm : {early, late})
                {
                    const graph::CornerBinding &binding = *in_.binding[mm];
                    const le::liberty::CompiledCell *cell = binding.cells[p.instance];
                    if (!cell)
                        continue;
                    if (const std::vector<Minimums> &pins = cells_.at(cell); !pins.empty())
                        if (const int index = cell == n_.instances()[p.instance].shape ? p.lib_pin : cell->pin(p.name); index >= 0)
                            for (const PulseKind kind : {PulseKind::high, PulseKind::low, PulseKind::period})
                                add(kind, pins[static_cast<std::size_t>(index)][at(kind)]);
                    for (const std::uint32_t c : graph_.checks_at(v))
                    {
                        if (network_.arcs_ptr()->check_disabled(c) || binding.check_arc(c) < 0)
                            continue;
                        const le::liberty::CompiledArc &arc = cell->arcs[static_cast<std::size_t>(binding.check_arc(c))];
                        const bool width = arc.timing_type == le::LibertyTimingType::MIN_PULSE_WIDTH;
                        if (!width && arc.timing_type != le::LibertyTimingType::MINIMUM_PERIOD)
                            continue;
                        const delaycalc::Thresholds thresholds = delaycalc::Thresholds::of(binding.libraries[p.instance]);
                        // rise_constraint is for the pulse a rising edge starts.
                        for (int rf : {rise, fall})
                            if (const auto *table = arc.table(rf == rise ? le::LibertyTableKind::RISE_CONSTRAINT : le::LibertyTableKind::FALL_CONSTRAINT))
                            {
                                const double slew = thresholds.to_table(delays_.slew(v, late, rf), rf);
                                add(!width ? PulseKind::period : rf == rise ? PulseKind::high : PulseKind::low,
                                    delaycalc::lookup(*table, {.related_transition = slew, .constrained_transition = slew}).value);
                            }
                    }
                }
                return out;
            }

            // The kinds a pin's cell has a limit for, whatever the mode switches off. The widths
            // and periods of other pins than clocks, such as a reset, count only where a clock gets there.
            std::uint8_t library_kinds(Index pin, VertexId v) const
            {
                std::uint8_t out = 0;
                const bool clock = clock_pin(pin);
                const netlist::FlatPin &p = n_.pins()[pin];
                for (int mm : {early, late})
                {
                    if (p.is_port())
                        break;
                    const graph::CornerBinding &binding = *in_.binding[mm];
                    const le::liberty::CompiledCell *cell = binding.cells[p.instance];
                    if (!cell)
                        continue;
                    if (const std::vector<Minimums> &pins = cells_.at(cell); clock && !pins.empty())
                        if (const int index = cell == n_.instances()[p.instance].shape ? p.lib_pin : cell->pin(p.name); index >= 0)
                            for (std::size_t k = 0; k < pulse_kinds; ++k)
                                if (is_set(pins[static_cast<std::size_t>(index)][k]))
                                    out |= pulse_bit(static_cast<PulseKind>(k));
                    for (const std::uint32_t c : graph_.checks_at(v))
                    {
                        if (binding.check_arc(c) < 0)
                            continue;
                        const le::liberty::CompiledArc &arc = cell->arcs[static_cast<std::size_t>(binding.check_arc(c))];
                        if (clock && arc.timing_type == le::LibertyTimingType::MINIMUM_PERIOD)
                            out |= pulse_bit(PulseKind::period);
                        if (clock && arc.timing_type == le::LibertyTimingType::MIN_PULSE_WIDTH)
                        {
                            if (arc.table(le::LibertyTableKind::RISE_CONSTRAINT))
                                out |= pulse_bit(PulseKind::high);
                            if (arc.table(le::LibertyTableKind::FALL_CONSTRAINT))
                                out |= pulse_bit(PulseKind::low);
                        }
                        if (skew_from(arc.timing_type) >= 0 && graph_.checks()[c].related != graph::none)
                            out |= pulse_bit(PulseKind::skew);
                    }
                }
                return out;
            }

            // The shortest time from an edge of one kind to the next of another.
            static double shortest(const Clock &clock, int from, int to)
            {
                const std::vector<double> &w = clock.waveform;
                const std::size_t step = from == to ? 2 : 1;
                double out = std::numeric_limits<double>::infinity();
                for (std::size_t i = static_cast<std::size_t>(from); i < w.size(); i += 2)
                    out = std::min(out, (i + step < w.size() ? w[i + step] : w[(i + step) % w.size()] + clock.period) - w[i]);
                return out;
            }

            // How long the clock is high or low, with the pulse of the least width.
            std::optional<PulseCheck> width(const ClockNetwork::At &here, PulseKind kind, Crpr::Way &opens, Crpr::Way &closes) const
            {
                const Clock &clock = network_.clocks()[static_cast<std::size_t>(here.clock)];
                const ClockPoint &point = network_.points(here.clock)[static_cast<std::size_t>(here.point)];
                const int open = kind == PulseKind::high ? rise : fall, close = 1 - open;
                const auto arrival = [&](int mm, int edge, int rf) { return clocks_.arrival(here.clock, here.point, mm, edge, rf); };
                const auto latency = [&](int edge, int rf)
                {
                    const auto own = [&](int mm) { return arrival(mm, edge, rf) - clocks_.raw(here.clock, here.point, mm, edge, rf); };
                    return own(late) - own(early);
                };
                std::optional<PulseCheck> worst;
                if (!clock.valid)
                    return worst;
                for (int edge : {rise, fall})
                {
                    if (!point.reaches(edge, open))
                        continue;
                    int ends = 1 - edge;
                    double ideal = 0;
                    if (point.reaches(ends, close))
                        ideal = shortest(clock, edge, ends);
                    // A pulse generator makes both from one edge: its delays are the width.
                    else if (point.reaches(edge, close) && point.propagated)
                    {
                        ends = edge;
                        if (!(arrival(early, edge, close) > arrival(early, edge, open)))
                            ideal = shortest(clock, edge, edge);
                    }
                    else
                        continue;
                    // Two transitions from one and the same edge don't jitter apart.
                    const Jitter &jitter = jitter_[static_cast<std::size_t>(here.clock)];
                    PulseCheck c{.kind = kind, .clock = here.clock, .ideal = ideal, .opens = arrival(late, edge, open), .closes = arrival(early, ends, close),
                                 .jitter = ends != edge ? jitter.duty : ideal > 0 ? jitter.cycle : 0.0,
                                 .start = {edge, here.point, open}, .end = {ends, here.point, close}};
                    if (!is_set(c.opens) || !is_set(c.closes))
                        continue;
                    if (clocks_.sigmas() != 0)
                        c.variation = margin(clocks_.sigmas(), clocks_.spread(here.clock, here.point, late, edge, open) + clocks_.spread(here.clock, here.point, early, ends, close));
                    if (crpr_)
                    {
                        crpr_->way({.clock = here.clock, .point = here.point, .edge = edge, .rf = open}, late, opens);
                        crpr_->way({.clock = here.clock, .point = here.point, .edge = ends, .rf = close}, early, closes);
                        // An ideal network's latency isn't in the ways' pins.
                        c.credit = crpr_->credit(opens, closes, edge == ends && ideal == 0) + std::max(0.0, std::min(latency(edge, open), latency(ends, close)));
                    }
                    if (!worst || c.actual() < worst->actual())
                        worst = c;
                }
                return worst;
            }

            std::optional<PulseCheck> period(const ClockNetwork::At &here) const
            {
                const Clock &clock = network_.clocks()[static_cast<std::size_t>(here.clock)];
                const ClockPoint &point = network_.points(here.clock)[static_cast<std::size_t>(here.point)];
                std::optional<PulseCheck> worst;
                if (!clock.valid)
                    return worst;
                for (int edge : {rise, fall})
                    if (point.reaches(edge, rise) || point.reaches(edge, fall))
                        if (const double ideal = shortest(clock, edge, edge); !worst || ideal < worst->ideal)
                            worst = PulseCheck{.kind = PulseKind::period, .clock = here.clock, .ideal = ideal, .jitter = jitter_[static_cast<std::size_t>(here.clock)].cycle,
                                               .start = {.edge = edge}, .end = {.edge = edge}};
                return worst;
            }

            // The related pin's transition of a skew check; -1 for another check.
            static int skew_from(le::LibertyTimingType type)
            {
                return type == le::LibertyTimingType::SKEW_RISING ? rise : type == le::LibertyTimingType::SKEW_FALLING ? fall : -1;
            }
            bool has_skews() const
            {
                return std::ranges::any_of(graph_.checks(), [&](const graph::CheckArc &c)
                                           { return skew_from(n_.instances()[c.instance].shape->arcs[static_cast<std::size_t>(c.arc)].timing_type) >= 0; });
            }

            // The longest time from an edge of one kind to the next of the other.
            static double longest(const Clock &clock, int from)
            {
                const std::vector<double> &w = clock.waveform;
                double out = 0;
                for (std::size_t i = static_cast<std::size_t>(from); i < w.size(); i += 2)
                    out = std::max(out, (i + 1 < w.size() ? w[i + 1] : w[0] + clock.period) - w[i]);
                return out;
            }

            // The worst skew at `v`, from an edge at a related pin to the first of the
            // same clock from then on here. False: some have no clock in common.
            bool skew(VertexId v, std::optional<PulseCheck> &worst, Crpr::Way &opens, Crpr::Way &closes) const
            {
                bool met = true;
                for (const std::uint32_t c : graph_.checks_at(v))
                {
                    const graph::CheckArc &check = graph_.checks()[c];
                    if (check.related == graph::none || network_.arcs_ptr()->check_disabled(c) || network_.arcs_ptr()->value(check.related))
                        continue;
                    for (int mm : {early, late})
                    {
                        const graph::CornerBinding &binding = *in_.binding[mm];
                        if (binding.check_arc(c) < 0)
                            continue;
                        const le::liberty::CompiledArc &arc = binding.cells[check.instance]->arcs[static_cast<std::size_t>(binding.check_arc(c))];
                        const int from_rf = skew_from(arc.timing_type);
                        if (from_rf < 0)
                            continue;
                        const delaycalc::Thresholds thresholds = delaycalc::Thresholds::of(binding.libraries[check.instance]);
                        bool any = false;
                        for (const ClockNetwork::At &here : network_.at(v))
                        {
                            const int from = network_.point(here.clock, check.related);
                            const Clock &clock = network_.clocks()[static_cast<std::size_t>(here.clock)];
                            if (from < 0 || !clock.valid)
                                continue;
                            any = true;
                            for (int rf : {rise, fall})
                            {
                                const auto *table = arc.table(rf == rise ? le::LibertyTableKind::RISE_CONSTRAINT : le::LibertyTableKind::FALL_CONSTRAINT);
                                if (!table)
                                    continue;
                                const double limit = delaycalc::lookup(*table, {.related_transition = thresholds.to_table(delays_.slew(check.related, early, from_rf), from_rf),
                                                                                .constrained_transition = thresholds.to_table(delays_.slew(v, late, rf), rf)})
                                                         .value;
                                for (int edge : {rise, fall})
                                    for (int from_edge : {rise, fall})
                                    {
                                        const bool same = edge == from_edge;
                                        const Jitter &jitter = jitter_[static_cast<std::size_t>(here.clock)];
                                        PulseCheck s{.pin = graph_.vertices()[v].pin, .kind = PulseKind::skew, .on = netlist::none, .clock = here.clock,
                                                     .ideal = same ? 0.0 : longest(clock, from_edge),
                                                     .opens = clocks_.arrival(here.clock, from, early, from_edge, from_rf),
                                                     .closes = clocks_.arrival(here.clock, here.point, late, edge, rf),
                                                     .jitter = same ? 0.0 : jitter.duty, .limit = limit, .from = graph_.vertices()[check.related].pin,
                                                     .start = {from_edge, from, from_rf}, .end = {edge, here.point, rf}};
                                        if (!is_set(s.opens) || !is_set(s.closes))
                                            continue;
                                        if (skew_crpr_)
                                        {
                                            skew_crpr_->way({.clock = here.clock, .point = here.point, .edge = edge, .rf = rf}, late, closes);
                                            skew_crpr_->way({.clock = here.clock, .point = from, .edge = from_edge, .rf = from_rf}, early, opens);
                                            s.credit = skew_crpr_->credit(closes, opens, same);
                                        }
                                        if (clocks_.sigmas() != 0)
                                        {
                                            const Spread varies = clocks_.spread(here.clock, here.point, late, edge, rf) + clocks_.spread(here.clock, from, early, from_edge, from_rf);
                                            s.variation = margin(clocks_.sigmas(), varies - (skew_crpr_ ? skew_crpr_->shared_spread(closes, opens) : Spread{}));
                                        }
                                        if (!worst || s.slack() < worst->slack())
                                            worst = s;
                                    }
                            }
                        }
                        met = met && any;
                    }
                }
                return met;
            }

            void check(Index pin, std::uint8_t &checked, std::uint8_t &unchecked, std::uint8_t &limited, std::vector<PulseCheck> &out, Crpr::Way &opens, Crpr::Way &closes) const
            {
                const VertexId v = graph_.vertex(pin, false);
                const auto on_pin = on_pins_.find(pin);
                limited = library_kinds(pin, v);
                for (std::size_t k = 0; k < pulse_kinds; ++k)
                    if (on_pin != on_pins_.end() && is_set(on_pin->second[k]))
                        limited |= pulse_bit(static_cast<PulseKind>(k));
                limited &= kinds_;
                if (network_.arcs_ptr()->value(v))
                    return;
                const Minimums own = library(pin, v);
                const auto on_cell = on_cells_.find(n_.pins()[pin].instance);
                std::array<std::optional<PulseCheck>, pulse_kinds> worst;
                // A bidirectional pin's two sides may have other clocks.
                const VertexId sides[] = {v, graph_.vertex(pin, true)};
                bool reached = false;
                unchecked = 0;
                for (const VertexId side : std::span(sides).first(sides[0] == sides[1] ? 1 : 2))
                    for (const ClockNetwork::At &here : network_.at(side))
                    {
                        reached = true;
                        const bool sink = network_.points(here.clock)[static_cast<std::size_t>(here.point)].sink;
                        for (const PulseKind kind : {PulseKind::high, PulseKind::low, PulseKind::period})
                        {
                            if (!(kinds_ & pulse_bit(kind)))
                                continue;
                            Longest t;
                            t.add(own[at(kind)], PulseSource::library);
                            if (sink)
                            {
                                t.add(design_[at(kind)], PulseSource::design);
                                t.add(on_clocks_[static_cast<std::size_t>(here.clock)][at(kind)], PulseSource::clock);
                                if (on_cell != on_cells_.end())
                                    t.add(on_cell->second[at(kind)], PulseSource::cell, on_cell->first);
                            }
                            if (on_pin != on_pins_.end())
                                t.add(on_pin->second[at(kind)], PulseSource::pin, pin);
                            if (!is_set(t.limit))
                                continue;
                            limited |= pulse_bit(kind);
                            auto c = kind == PulseKind::period ? period(here) : width(here, kind, opens, closes);
                            if (!c)
                            {
                                unchecked = 1;
                                continue;
                            }
                            c->pin = pin;
                            c->source = t.source;
                            c->on = t.on;
                            c->limit = t.limit;
                            if (!worst[at(kind)] || c->slack() < worst[at(kind)]->slack())
                                worst[at(kind)] = c;
                        }
                    }
                if ((kinds_ & pulse_bit(PulseKind::skew)) && !skew(v, worst[at(PulseKind::skew)], opens, closes))
                    unchecked = 1;
                for (const auto &c : worst)
                    if (c)
                    {
                        checked |= pulse_bit(c->kind);
                        out.push_back(*c);
                    }
                if (!reached)
                    for (const PulseKind kind : {PulseKind::high, PulseKind::low, PulseKind::period})
                        if ((kinds_ & pulse_bit(kind)) && (is_set(own[at(kind)]) || (on_pin != on_pins_.end() && is_set(on_pin->second[at(kind)]))))
                            unchecked = 1;
            }
        };
    }

    PulseChecks check_pulses(const le::Root &root, const Slacks &slacks, std::uint8_t kinds, bool passing, util::Executor *executor, util::MessageLog *messages)
    {
        return PulseChecker(root, slacks, kinds, passing, executor, messages).run();
    }
}
