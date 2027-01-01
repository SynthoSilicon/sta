#include "search/coverage.hpp"

#include "search/clock_groups.hpp"
#include "search/constants.hpp"
#include "search/pulses.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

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
        using K = CoverKind;

        bool is_set(double x) { return x == x; }

        // The checks a library's timing group of this type makes, one for each analysis (or -1).
        struct Kinds
        {
            int of[2] = {-1, -1};
        };
        Kinds kinds_of(le::LibertyTimingType type, bool gate)
        {
            using T = le::LibertyTimingType;
            const auto one = [](int mm, K kind)
            {
                Kinds out;
                out.of[mm] = static_cast<int>(kind);
                return out;
            };
            switch (type)
            {
            case T::SETUP_RISING:
            case T::SETUP_FALLING:
                return one(late, gate ? K::gate_setup : K::setup);
            case T::HOLD_RISING:
            case T::HOLD_FALLING:
                return one(early, gate ? K::gate_hold : K::hold);
            case T::RECOVERY_RISING:
            case T::RECOVERY_FALLING:
                return one(late, K::recovery);
            case T::REMOVAL_RISING:
            case T::REMOVAL_FALLING:
                return one(early, K::removal);
            case T::NON_SEQ_SETUP_RISING:
            case T::NON_SEQ_SETUP_FALLING:
                return one(late, K::data_setup);
            case T::NON_SEQ_HOLD_RISING:
            case T::NON_SEQ_HOLD_FALLING:
                return one(early, K::data_hold);
            case T::NOCHANGE_HIGH_HIGH:
            case T::NOCHANGE_HIGH_LOW:
            case T::NOCHANGE_LOW_HIGH:
            case T::NOCHANGE_LOW_LOW:
                return {{static_cast<int>(K::nochange_hold), static_cast<int>(K::nochange_setup)}};
            default:
                return {};
            }
        }
        // That of a timed check, or of an arrival one leaves out.
        K kind_of(CheckKind kind, int mm, bool gate)
        {
            switch (kind)
            {
            case CheckKind::setup:
                return gate ? K::gate_setup : K::setup;
            case CheckKind::hold:
                return gate ? K::gate_hold : K::hold;
            case CheckKind::recovery:
                return K::recovery;
            case CheckKind::removal:
                return K::removal;
            case CheckKind::data_setup:
                return K::data_setup;
            case CheckKind::data_hold:
                return K::data_hold;
            case CheckKind::nochange_setup:
                return K::nochange_setup;
            case CheckKind::nochange_hold:
                return K::nochange_hold;
            case CheckKind::output:
            case CheckKind::unconstrained:
                break;
            }
            return mm == late ? K::output_setup : K::output_hold;
        }
        bool is_pulse(K kind) { return kind >= K::pulse_high; }
        PulseKind pulse_of(K kind) { return static_cast<PulseKind>(static_cast<int>(kind) - static_cast<int>(K::pulse_high)); }
        bool is_output(K kind) { return kind == K::output_setup || kind == K::output_hold; }
        int analysis(K kind)
        {
            return kind == K::hold || kind == K::removal || kind == K::gate_hold || kind == K::data_hold || kind == K::nochange_hold || kind == K::output_hold ? early : late;
        }

        // What both functions know of the design.
        struct Design
        {
            const Slacks &slacks;
            const ClockNetwork &network;
            const graph::TimingGraph &graph;
            const netlist::FlatNetlist &n;

            explicit Design(const Slacks &s) : slacks(s), network(s.arrivals().clocks().network()), graph(network.graph()), n(graph.netlist()) {}

            Index pin_of(VertexId v) const { return v == graph::none ? netlist::none : graph.vertices()[v].pin; }
            const le::liberty::CompiledArc &arc(std::uint32_t c) const
            {
                const graph::CheckArc &check = graph.checks()[c];
                return n.instances()[check.instance].shape->arcs[static_cast<std::size_t>(check.arc)];
            }
            Kinds kinds(std::uint32_t c) const
            {
                const graph::CheckArc &check = graph.checks()[c];
                return check.related == graph::none ? Kinds{} : kinds_of(arc(c).timing_type, n.instances()[check.instance].shape->is_clock_gate);
            }
            // Whether a check against the pins of `cell` is of the clock-gating kinds. (Those of
            // registers and latches are checked against the library's, a plain cell has no such.)
            bool gate(Index pin) const
            {
                const Index i = n.pins()[pin].instance;
                if (i == netlist::none)
                    return false;
                const le::liberty::CompiledCell *cell = n.instances()[i].shape;
                return cell && (cell->is_clock_gate || !network.gates_at(graph.vertex(pin, false)).empty());
            }
            // Both vertices of a pin, or its only one.
            template <typename Fn>
            void each_vertex(Index pin, Fn fn) const
            {
                const VertexId load = graph.vertex(pin, false), driver = graph.vertex(pin, true);
                fn(load);
                if (driver != load)
                    fn(driver);
            }
        };

        // (set_data_check's pins, constrained first, and its analysis), sorted, each once.
        struct DataPair
        {
            Index to, from;
            int mm;
            friend auto operator<=>(const DataPair &, const DataPair &) = default;
        };
        std::vector<DataPair> data_pairs(const le::Root &root, const ClockNetwork &network)
        {
            std::vector<DataPair> out;
            for (const sdc::CompiledConstraint *c : network.sdc_ptr()->of(le::ChangeKlass::StaDataCheck))
                if (const le::StaDataCheckData *d = root.get_sta_data_check(le::StaDataCheckId{c->index, c->generation}); d && c->points.size() == 2)
                    for (const Index from : c->points[0].pins)
                        for (const Index to : c->points[1].pins)
                            for (const int mm : {early, late})
                                if (d->setup_hold == le::StaSetupHold::BOTH || (d->setup_hold == le::StaSetupHold::SETUP) == (mm == late))
                                    out.push_back({to, from, mm});
            std::ranges::sort(out);
            out.erase(std::ranges::unique(out).begin(), out.end());
            return out;
        }
    }

    std::vector<Covered> covered(const le::Root &root, const Slacks &slacks, util::Executor *executor)
    {
        const Design d(slacks);
        const std::vector<DataPair> pairs = data_pairs(root, d.network);
        const PulseChecks pulses = check_pulses(root, slacks, (1u << pulse_kinds) - 1, false, executor, nullptr);
        const std::size_t pins = d.n.pins().size();
        constexpr std::size_t grain = 1024;
        std::vector<std::vector<Covered>> parts(util::Executor::chunk_count(pins, grain));
        const auto body = [&](std::size_t begin, std::size_t end)
        {
            std::vector<Covered> &out = parts[begin / grain];
            for (Index pin = static_cast<Index>(begin); pin < end; ++pin)
            {
                const std::size_t first = out.size();
                const auto add = [&](K kind, Index related, bool timed) { out.push_back({{pin, kind, related}, timed}); };
                d.each_vertex(pin,
                              [&](VertexId v)
                              {
                                  for (const std::uint32_t c : d.graph.checks_at(v))
                                      for (const int kind : d.kinds(c).of)
                                          if (kind >= 0)
                                              add(static_cast<K>(kind), d.pin_of(d.graph.checks()[c].related), false);
                                  for (const ClockGate &g : d.network.gates_at(v))
                                      for (const K kind : {K::gate_setup, K::gate_hold})
                                          add(kind, d.pin_of(g.clock_pin), false);
                              });
                for (auto it = std::ranges::lower_bound(pairs, pin, {}, &DataPair::to); it != pairs.end() && it->to == pin; ++it)
                    add(it->mm == late ? K::data_setup : K::data_hold, it->from, false);
                if (const netlist::FlatPin &p = d.n.pins()[pin]; p.is_port() && p.loads())
                    for (const K kind : {K::output_setup, K::output_hold})
                        add(kind, netlist::none, false);
                if (out.size() != first)
                    d.each_vertex(pin,
                                  [&](VertexId v)
                                  {
                                      const bool gate = d.gate(pin);
                                      slacks.for_each_check(
                                          v, [&](const Check &c)
                                          { add(kind_of(c.kind, c.mm, gate), d.pin_of(c.against != graph::none ? c.against : c.clock_vertex), true); });
                                  });
                for (std::size_t k = 0; k < pulse_kinds; ++k)
                    if (const std::uint8_t bit = pulse_bit(static_cast<PulseKind>(k)); pulses.limited[pin] & bit)
                        add(static_cast<K>(static_cast<std::size_t>(K::pulse_high) + k), netlist::none, pulses.checked[pin] & bit);
                // Each once, timed when one of them is.
                const auto own = out.begin() + static_cast<std::ptrdiff_t>(first);
                std::sort(own, out.end(), [](const Covered &a, const Covered &b) { return a.check != b.check ? a.check < b.check : a.timed > b.timed; });
                out.erase(std::unique(own, out.end(), [](const Covered &a, const Covered &b) { return a.check == b.check; }), out.end());
            }
        };
        if (executor)
            executor->parallel_for(pins, grain, body);
        else
            for (std::size_t begin = 0; begin < pins; begin += grain)
                body(begin, std::min(pins, begin + grain));
        std::vector<Covered> out;
        std::size_t size = 0;
        for (const auto &part : parts)
            size += part.size();
        out.reserve(size);
        for (auto &part : parts)
        {
            out.insert(out.end(), part.begin(), part.end());
            part = {};
        }
        return out;
    }

    namespace
    {
        class CauseFinder
        {
        public:
            CauseFinder(const le::Root &root, const CoverageInputs &in)
                : root_(root), in_(in), d_(in.slacks), slacks_(&in.slacks), arcs_(*d_.network.arcs_ptr()), sdc_(*d_.network.sdc_ptr()),
                  cuts_(ModeArcs::cuts(root, &sdc_, d_.graph, in.leaves, in.preset_clear, in.power)), constants_(constants(root, d_.network)), pairs_(data_pairs(root, d_.network))
            {
                for (const sdc::CompiledConstraint *c : sdc_.of(le::ChangeKlass::StaIoDelay))
                    if (const le::StaIoDelayData *delay = root.get_sta_io_delay(le::StaIoDelayId{c->index, c->generation}))
                        for (const Index pin : c->targets.pins)
                            delays_[{pin, delay->output}].push_back(delay);
                for (const sdc::CompiledConstraint *c : sdc_.of(le::ChangeKlass::StaClockSense))
                    if (const le::StaClockSenseData *sense = root.get_sta_clock_sense(le::StaClockSenseId{c->index, c->generation});
                        sense && sense->sense == le::StaClockSenseKind::STOP_PROPAGATION)
                        for (const Index pin : c->targets.pins)
                            stops_[{pin, sense->data}] = sense;
                for_each_clock_group_pair(root, d_.network,
                                          [&](const le::StaClockGroupsData &groups, int a, int b)
                                          {
                                              if (!groups.allow_paths)
                                                  apart_.try_emplace({a, b}, &groups);
                                          });
            }

            // Lets false paths go on to their ends, so that they are seen there.
            Result<void> follow_false_paths()
            {
                if (in_.slacks.arrivals().exceptions().empty())
                    return {};
                SlackInputs in = in_.slacks.inputs();
                ArrivalOptions options = in.arrivals->options();
                options.every_exception = true;
                const auto arrivals = Arrivals::run(root_, in.arrivals->clocks_ptr(), options, in_.executor, nullptr);
                if (!arrivals)
                    return std::unexpected(arrivals.error());
                in.arrivals = *arrivals;
                in.crpr = false;
                auto slacks = Slacks::run(root_, std::move(in), in_.executor, nullptr);
                if (!slacks)
                    return std::unexpected(slacks.error());
                every_ = std::move(*slacks);
                slacks_ = every_.get();
                return {};
            }

            Cause of(const DesignCheck &check)
            {
                const VertexId v = d_.graph.vertex(check.pin, false), related = check.related == netlist::none ? graph::none : d_.graph.vertex(check.related, false);
                if (is_pulse(check.kind))
                    return pulse(check, v);
                const bool data = check.kind == K::data_setup || check.kind == K::data_hold;
                const int mm = analysis(check.kind);
                // Whose check it is: the library's, or one the mode makes.
                std::optional<Cause> cut;
                bool library = false, live = false;
                d_.each_vertex(check.pin,
                               [&](VertexId side)
                               {
                                   for (const std::uint32_t c : d_.graph.checks_at(side))
                                       if (d_.kinds(c).of[mm] == static_cast<int>(check.kind) && d_.pin_of(d_.graph.checks()[c].related) == check.related)
                                       {
                                           library = true;
                                           if (cuts_.checks[c].why != ArcCut::Why::none)
                                               cut = cut ? cut : cut_by(cuts_.checks[c], d_.graph.checks()[c].instance);
                                           else if (has_time(c, mm))
                                               live = true;
                                       }
                               });
                const bool gate = !library && (check.kind == K::gate_setup || check.kind == K::gate_hold);
                if (gate && std::ranges::none_of(d_.network.gates_at(v), [&](const ClockGate &g) { return d_.pin_of(g.clock_pin) == check.related; }))
                    return {.why = Untimed::absent, .pin = netlist::none, .by = {}};
                if (!library && data && !std::ranges::binary_search(pairs_, DataPair{check.pin, check.related, mm}))
                    return {.why = Untimed::absent, .pin = netlist::none, .by = {}};
                const SlackInputs &in = in_.slacks.inputs();
                if (!(mm == late ? in.setup : in.hold))
                    return {.why = Untimed::analysis_off, .pin = netlist::none, .by = {}};
                for (const VertexId side : {v, related})
                    if (side != graph::none && arcs_.off(side))
                        return off(side);
                if (library && !live)
                    return cut ? *cut : Cause{.why = Untimed::no_library_time, .pin = check.pin, .by = {}};
                for (const VertexId side : {v, related})
                    if (side != graph::none && arcs_.value(side))
                        return constant(side);
                if (is_output(check.kind))
                {
                    if (const auto missing = delay_missing(check.pin, true, mm))
                        return *missing;
                }
                else if (!data && !clocked(related))
                    return back(related, Way::clock);
                if (gate && !in_.slacks.gates_clock(v, related))
                    return {.why = Untimed::gate_unclear, .pin = check.pin, .by = {}};
                if (!launched(v, mm))
                    return back(v, mm == late ? Way::late : Way::early);
                // The other data is early for setup and late for hold.
                if (data && !launched(related, 1 - mm) && !clocked(related))
                    return back(related, mm == late ? Way::early : Way::late);
                return left_out(check, v);
            }

        private:
            const le::Root &root_;
            const CoverageInputs &in_;
            const Design d_;
            std::shared_ptr<const Slacks> every_;
            const Slacks *slacks_; // every_, or the scenario's own
            const ModeArcs &arcs_;
            const sdc::CompiledSdc &sdc_;
            const ArcCuts cuts_;
            const std::vector<Constant> constants_;
            const std::vector<DataPair> pairs_;
            // By port, and whether it is the output delays; by pin, and whether it is for data.
            std::map<std::pair<Index, bool>, std::vector<const le::StaIoDelayData *>> delays_;
            std::map<std::pair<Index, bool>, const le::StaClockSenseData *> stops_;
            std::map<std::pair<int, int>, const le::StaClockGroupsData *> apart_;

            // What is followed back: data of one analysis, or a clock.
            enum class Way
            {
                early,
                late,
                clock,
            };
            std::unordered_map<VertexId, Cause> known_[3];

            bool has_time(std::uint32_t c, int mm) const
            {
                const graph::CornerBinding &binding = *in_.slacks.inputs().binding[mm];
                if (binding.check_arc(c) < 0)
                    return false;
                const le::liberty::CompiledArc &arc = binding.cells[d_.graph.checks()[c].instance]->arcs[static_cast<std::size_t>(binding.check_arc(c))];
                return arc.table(le::LibertyTableKind::RISE_CONSTRAINT) || arc.table(le::LibertyTableKind::FALL_CONSTRAINT);
            }
            bool clocked(VertexId v) const
            {
                return std::ranges::any_of(d_.network.at(v), [&](const ClockNetwork::At &at) { return d_.network.clocks()[static_cast<std::size_t>(at.clock)].valid; });
            }
            // Whether data that a clock launches gets there.
            bool launched(VertexId v, int mm) const
            {
                return std::ranges::any_of(slacks_->arrivals().at(v), [&](const Arrival &a) { return Arrivals::tag(a.tag).clock >= 0 && (is_set(a.v[mm][rise]) || is_set(a.v[mm][fall])); });
            }

            Cause off(VertexId v) const
            {
                Cause out{.why = Untimed::off, .pin = d_.pin_of(v), .by = {}};
                if (in_.power)
                    if (const power::Rails rails = in_.power->supplies()->rails(out.pin); in_.power->off(rails))
                        out.by = SupplyOff{in_.power->off(rails.power) ? rails.power : rails.ground};
                return out;
            }
            // Where a constant comes from.
            Cause constant(VertexId v) const
            {
                Cause out{.why = Untimed::constant, .pin = d_.pin_of(v), .by = {}};
                const auto find = [&](VertexId at)
                {
                    const auto it = std::ranges::lower_bound(constants_, at, {}, &Constant::vertex);
                    return it != constants_.end() && it->vertex == at ? &*it : nullptr;
                };
                const Constant *c = find(v);
                if (c && c->origin == Constant::Origin::logic && !c->from.empty())
                    c = find(c->from.front());
                if (!c)
                    return out;
                out.pin = d_.pin_of(c->vertex);
                if (c->origin == Constant::Origin::given)
                    out.by = root_.get_sta_case_analysis(c->by);
                else if (c->origin == Constant::Origin::tie)
                    out.by = Tie{d_.n.pins()[out.pin].instance};
                else if (c->origin == Constant::Origin::power && in_.power)
                    for (const power::Isolation &one : in_.power->supplies()->isolations())
                        if (one.instance == d_.n.pins()[out.pin].instance)
                            out.by = IsolatedBy{one.strategy};
                return out;
            }
            // What the constants at a cell's pins are from: of the first of them.
            Cause condition(Index instance) const
            {
                Cause out{.why = Untimed::condition, .pin = netlist::none, .by = {}};
                const netlist::FlatInstance &cell = d_.n.instances()[instance];
                for (Index pin = cell.first_pin; pin < cell.first_pin + cell.pin_count; ++pin)
                    if (const VertexId v = d_.graph.vertex(pin, false); arcs_.value(v) || arcs_.makes(v, rise) != arcs_.makes(v, fall))
                    {
                        const Cause from = constant(v);
                        out.pin = from.pin;
                        out.by = from.by;
                        break;
                    }
                return out;
            }
            Cause cut_by(const ArcCut &cut, Index instance) const
            {
                using Why = ArcCut::Why;
                switch (cut.why)
                {
                case Why::disabled:
                    return {.why = Untimed::disabled, .pin = netlist::none, .by = root_.get_sta_disable_timing(cut.by)};
                case Why::constant:
                    return constant(cut.pin);
                case Why::condition:
                    return condition(instance);
                case Why::off:
                    return off(cut.pin);
                case Why::loop:
                    return {.why = Untimed::loop, .pin = netlist::none, .by = {}};
                case Why::preset_clear:
                    return {.why = Untimed::preset_clear, .pin = netlist::none, .by = {}};
                case Why::none:
                    break;
                }
                return {};
            }

            // What keeps a port's delays from timing it.
            std::optional<Cause> delay_missing(Index port, bool output, int mm) const
            {
                const auto found = delays_.find({port, output});
                if (found == delays_.end())
                    return Cause{.why = Untimed::no_delay, .pin = port, .by = {}};
                const le::StaIoDelayData *clockless = nullptr;
                for (const le::StaIoDelayData *delay : found->second)
                {
                    if (delay->min_max != le::StaMinMax::BOTH && (delay->min_max == le::StaMinMax::MAX) != (mm == late))
                        continue;
                    if (const int clock = d_.network.clock(delay->clock); clock >= 0 && d_.network.clocks()[static_cast<std::size_t>(clock)].valid)
                        return std::nullopt;
                    clockless = delay;
                }
                if (clockless)
                    return Cause{.why = clockless->clock.empty() ? Untimed::delay_without_clock : Untimed::no_clock, .pin = port, .by = clockless};
                return Cause{.why = Untimed::no_delay, .pin = port, .by = found->second.front()};
            }

            Cause pulse(const DesignCheck &check, VertexId v)
            {
                std::vector<VertexId> sides;
                d_.each_vertex(check.pin, [&](VertexId side) { sides.push_back(side); });
                if (arcs_.off(v))
                    return off(v);
                if (arcs_.value(v))
                    return constant(v);
                if (std::ranges::none_of(sides, [&](VertexId side) { return clocked(side); }))
                    return back(v, Way::clock);
                using T = le::LibertyTimingType;
                for (const std::uint32_t c : d_.graph.checks_at(v))
                {
                    const T type = d_.arc(c).timing_type;
                    const PulseKind kind = pulse_of(check.kind);
                    const bool own = kind == PulseKind::period ? type == T::MINIMUM_PERIOD : kind == PulseKind::skew ? type == T::SKEW_RISING || type == T::SKEW_FALLING : type == T::MIN_PULSE_WIDTH;
                    if (own && cuts_.checks[c].why != ArcCut::Why::none)
                        return cut_by(cuts_.checks[c], d_.graph.checks()[c].instance);
                    if (own && kind == PulseKind::skew && !clocked(d_.graph.checks()[c].related))
                        return back(d_.graph.checks()[c].related, Way::clock);
                }
                return {.why = Untimed::pulse_unknown, .pin = check.pin, .by = {}};
            }

            // Data that a clock launches gets to `v`, and so does a capturing clock.
            Cause left_out(const DesignCheck &check, VertexId v) const
            {
                Cause out{.why = Untimed::other, .pin = check.pin, .by = {}};
                const bool gate = d_.gate(check.pin);
                slacks_->for_each_left_out(
                    v, [&](const Slacks::LeftOut &l)
                    {
                        if (out.why != Untimed::other || kind_of(l.kind, l.mm, gate) != check.kind || d_.pin_of(l.against != graph::none ? l.against : l.clock_vertex) != check.related)
                            return;
                        out.pin = netlist::none;
                        if (l.false_path)
                        {
                            out.why = Untimed::false_path;
                            out.by = l.false_path->id;
                            return;
                        }
                        out.why = Untimed::clocks_apart;
                        if (const auto by = apart_.find({l.launch, l.capture}); by != apart_.end())
                            out.by = by->second;
                    });
                return out;
            }

            // Follows what doesn't get to `v` back to the reason. The vertices on the way have the same.
            Cause back(VertexId v, Way way)
            {
                std::vector<std::pair<VertexId, Way>> passed;
                Cause out;
                while (true)
                {
                    auto &known = known_[static_cast<std::size_t>(way)];
                    if (const auto it = known.find(v); it != known.end())
                    {
                        out = it->second;
                        break;
                    }
                    passed.emplace_back(v, way);
                    VertexId next = graph::none;
                    if (const auto here = stop(v, way, next))
                    {
                        out = *here;
                        break;
                    }
                    v = next;
                }
                for (const auto &[at, by] : passed)
                    known_[static_cast<std::size_t>(by)].emplace(at, out);
                return out;
            }

            // The reason, when it is at `v`; else the vertex before it to go on from. (Every step
            // goes to a lower level, or from data to the clock that should launch it.)
            std::optional<Cause> stop(VertexId v, Way &way, VertexId &next) const
            {
                const Index pin = d_.pin_of(v);
                const netlist::FlatPin &p = d_.n.pins()[pin];
                const graph::Vertex &vertex = d_.graph.vertices()[v];
                const auto here = [&](Untimed why, CauseObject by = {}) { return Cause{.why = why, .pin = pin, .by = by}; };
                if (arcs_.off(v))
                    return off(v);
                if (arcs_.value(v))
                    return constant(v);
                const bool clock = way == Way::clock;
                const int mm = way == Way::late ? late : early;
                if (d_.network.is_clock_source(v)) // data ends there, and the clock goes on as data, unless it has no edges
                    return clock || !clocked(v) ? here(Untimed::no_clock) : stop_at(pin, true).value_or(here(Untimed::other));
                if (p.is_port() && vertex.drives)
                    return clock ? here(Untimed::no_clock) : delay_missing(pin, false, mm).value_or(here(Untimed::other));
                std::optional<Cause> cut, preset, stopped;
                bool any = false, clockless = false;
                VertexId on = graph::none, launch = graph::none;
                d_.graph.for_each_in(
                    v, [&](EdgeId e)
                    {
                        const graph::Edge &edge = d_.graph.edges()[e];
                        any = true;
                        if (const ArcCut &by = cuts_.edges[e]; by.why != ArcCut::Why::none)
                        {
                            auto &into = by.why == ArcCut::Why::preset_clear ? preset : cut;
                            if (!into)
                                into = cut_by(by, d_.n.pins()[d_.pin_of(edge.from)].instance);
                            if (into->pin == netlist::none && (by.why == ArcCut::Why::loop || by.why == ArcCut::Why::preset_clear))
                                into->pin = pin;
                            return;
                        }
                        const ClockEdge kind = d_.network.edge_kind(e);
                        if (kind == ClockEdge::sequential)
                        {
                            if (clock)
                                clockless = true; // a divided clock that nothing defines
                            else if (launch == graph::none)
                                launch = edge.from;
                            return;
                        }
                        if (kind == ClockEdge::none)
                            return; // a latch's data to its output: its enable launches too
                        const auto &binding = in_.slacks.inputs().binding;
                        if (edge.kind == graph::EdgeKind::cell && binding[early]->edge_arc(e) < 0 && binding[late]->edge_arc(e) < 0)
                        {
                            if (!cut)
                                cut = here(Untimed::no_library_time);
                            return;
                        }
                        if (clock ? clocked(edge.from) : launched(edge.from, mm))
                            stopped = here(Untimed::other);
                        else if (on == graph::none)
                            on = edge.from;
                    });
                if (on != graph::none)
                {
                    next = on;
                    return std::nullopt;
                }
                if (launch != graph::none)
                {
                    if (clocked(launch))
                        return stop_at(pin, true).value_or(here(Untimed::other));
                    way = Way::clock;
                    next = launch;
                    return std::nullopt;
                }
                if (clockless)
                    return here(Untimed::no_clock);
                if (stopped)
                    if (const auto by = stop_at(pin, !clock))
                        return by;
                if (cut)
                    return cut;
                if (stopped)
                    return stopped;
                if (preset)
                    return preset;
                if (any)
                    return here(Untimed::other);
                if (vertex.drives && !p.is_port())
                    return here(d_.n.instances()[p.instance].black_box() ? Untimed::black_box : Untimed::no_library_time);
                return here(Untimed::not_connected);
            }
            std::optional<Cause> stop_at(Index pin, bool data) const
            {
                const auto by = stops_.find({pin, data});
                return by == stops_.end() ? std::nullopt : std::optional(Cause{.why = Untimed::stopped, .pin = pin, .by = by->second});
            }
        };
    }

    Result<std::vector<Cause>> why_untimed(const le::Root &root, const CoverageInputs &in, std::span<const DesignCheck> checks)
    {
        std::vector<Cause> out;
        if (checks.empty())
            return out;
        CauseFinder finder(root, in);
        if (auto done = finder.follow_false_paths(); !done)
            return std::unexpected(done.error());
        out.reserve(checks.size());
        for (const DesignCheck &check : checks)
            out.push_back(finder.of(check));
        return out;
    }
}
