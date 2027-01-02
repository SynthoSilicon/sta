#include "search/audit.hpp"

#include "search/clock_groups.hpp"
#include "search/latches.hpp"
#include "search/relations.hpp"
#include "upf/voltage_exceptions.hpp"

#include <algorithm>
#include <bit>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <tuple>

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
        using Object = Finding::Object;

        std::string count_of(std::size_t n, const char *what) { return std::format("{} {}{}", n, what, n == 1 ? "" : "s"); }

        class Auditor
        {
        public:
            Auditor(AuditKind kind, const le::Root &root, const AuditInputs &in)
                : kind_(kind), root_(root), in_(in), network_(in.network), graph_(network_.graph()), n_(graph_.netlist()), arcs_(*network_.arcs_ptr()),
                  sdc_(*network_.sdc_ptr())
            {
            }

            std::vector<Finding> run()
            {
                switch (kind_)
                {
                case AuditKind::clock_missing:
                case AuditKind::several_clocks:
                    clock_pins();
                    break;
                case AuditKind::clock_ideal:
                    ideal_clocks();
                    break;
                case AuditKind::clocks_unexpanded:
                    unexpanded();
                    break;
                case AuditKind::generated_clock_broken:
                    generated();
                    break;
                case AuditKind::input_without_delay:
                case AuditKind::output_without_delay:
                    ports_without_delay(kind_ == AuditKind::output_without_delay);
                    break;
                case AuditKind::delay_incomplete:
                    incomplete_delays();
                    break;
                case AuditKind::endpoint_unchecked:
                    unchecked_endpoints();
                    break;
                case AuditKind::latches_in_series:
                    latches_in_series();
                    break;
                case AuditKind::loop:
                    loops();
                    break;
                case AuditKind::black_box:
                    black_boxes();
                    break;
                case AuditKind::net_without_rc:
                    nets_without_rc();
                    break;
                case AuditKind::cell_without_currents:
                    cells_without_currents();
                    break;
                case AuditKind::cell_without_variation:
                    cells_without_variation();
                    break;
                case AuditKind::level_shifter_missing:
                    supply_problems(Object::pin, power::missing_level_shifters(graph_, *in_.supplies, in_.volts, in_.shift));
                    break;
                case AuditKind::level_shifter_wrong:
                    supply_problems(Object::cell, power::wrong_level_shifters(root_, graph_, *in_.supplies, in_.volts, in_.binding[late]->cells));
                    break;
                case AuditKind::isolation_missing:
                    supply_problems(Object::pin, power::missing_isolation(graph_, *in_.supplies, in_.states));
                    break;
                case AuditKind::always_on_switched:
                    supply_problems(Object::cell, power::switched_always_on(*in_.supplies));
                    break;
                case AuditKind::supply_mismatch:
                    supply_problems(Object::cell, power::mismatched_supplies(*in_.supplies));
                    break;
                case AuditKind::other_voltage:
                    other_voltages();
                    break;
                }
                return std::move(out_);
            }

        private:
            AuditKind kind_;
            const le::Root &root_;
            const AuditInputs &in_;
            const ClockNetwork &network_;
            const graph::TimingGraph &graph_;
            const netlist::FlatNetlist &n_;
            const ModeArcs &arcs_;
            const sdc::CompiledSdc &sdc_;
            std::vector<Finding> out_;

            void found(Object object, Index index, std::string why) { out_.push_back({kind_, object, index, {}, std::move(why)}); }
            void found_clock(std::string name, std::string why) { out_.push_back({kind_, Object::clock, netlist::none, std::move(name), std::move(why)}); }
            void supply_problems(Object object, std::vector<power::SupplyProblem> problems)
            {
                for (power::SupplyProblem &one : problems)
                    found(object, one.index, std::move(one.why));
            }
            // A cell once, with what early and late analysis have.
            void other_voltages()
            {
                std::map<Index, std::vector<std::string>> cells;
                for (const int mm : {late, early})
                    for (const power::OtherVoltage &one : power::other_voltages(*in_.supplies, in_.volts, *in_.binding[mm], mm == late))
                    {
                        std::string why = std::format("{} is at {:g} V ({}), and library {} is for {:g} V", one.pin, one.volts, in_.supplies->name(one.supply), one.library->name(), one.library_volts);
                        if (auto &all = cells[one.leaf]; std::ranges::find(all, why) == all.end())
                            all.push_back(std::move(why));
                    }
                for (const auto &[cell, all] : cells)
                {
                    std::string why;
                    for (const std::string &one : all)
                        why += (why.empty() ? "" : "; ") + one;
                    found(Object::cell, cell, std::move(why));
                }
            }
            const Clock &clock(int c) const { return network_.clocks()[static_cast<std::size_t>(c)]; }
            Index pin_of(VertexId v) const { return graph_.vertices()[v].pin; }
            std::string name(VertexId v) const { return n_.pin_name(pin_of(v)); }
            bool clocked(VertexId v) const
            {
                return std::ranges::any_of(network_.at(v), [&](const ClockNetwork::At &at) { return clock(at.clock).valid; });
            }

            // Setup, hold, recovery and removal: what data has to meet; whether it is
            // one of the late analysis.
            static std::optional<bool> data_check(le::LibertyTimingType type)
            {
                using T = le::LibertyTimingType;
                switch (type)
                {
                case T::SETUP_RISING:
                case T::SETUP_FALLING:
                case T::RECOVERY_RISING:
                case T::RECOVERY_FALLING:
                // (A no-change check is of both analyses.)
                case T::NOCHANGE_HIGH_HIGH:
                case T::NOCHANGE_HIGH_LOW:
                case T::NOCHANGE_LOW_HIGH:
                case T::NOCHANGE_LOW_LOW:
                    return true;
                case T::HOLD_RISING:
                case T::HOLD_FALLING:
                case T::REMOVAL_RISING:
                case T::REMOVAL_FALLING:
                    return false;
                default:
                    return std::nullopt;
                }
            }
            std::optional<bool> data_check(std::uint32_t c) const
            {
                const graph::CheckArc &check = graph_.checks()[c];
                if (check.related == graph::none || arcs_.check_disabled(c))
                    return std::nullopt;
                return data_check(n_.instances()[check.instance].shape->arcs[static_cast<std::size_t>(check.arc)].timing_type);
            }

            // The clock pins of registers, latches and clock-gating cells that
            // aren't switched off, in order.
            std::vector<VertexId> register_clock_pins() const
            {
                std::vector<std::uint8_t> is(graph_.vertices().size(), 0);
                for (std::uint32_t c = 0; c < graph_.checks().size(); ++c)
                    if (data_check(c))
                        is[graph_.checks()[c].related] = 1;
                for (EdgeId e = 0; e < graph_.edges().size(); ++e)
                    if (!graph_.edges()[e].removed && network_.edge_kind(e) == ClockEdge::sequential)
                        is[graph_.edges()[e].from] = 1;
                std::vector<VertexId> out;
                for (VertexId v = 0; v < is.size(); ++v)
                    if (is[v] && !arcs_.value(v))
                        out.push_back(v);
                return out;
            }

            void clock_pins()
            {
                const ClocksApart apart(root_, network_);
                for (const VertexId v : register_clock_pins())
                {
                    std::vector<int> here;
                    for (const ClockNetwork::At &at : network_.at(v))
                        if (clock(at.clock).valid)
                            here.push_back(at.clock);
                    if (kind_ == AuditKind::clock_missing)
                    {
                        if (here.empty())
                            found(Object::pin, pin_of(v), network_.at(v).empty() ? "" : std::format("{} gets there, but has no edges", clock(network_.at(v).front().clock).name));
                        continue;
                    }
                    // Those that some other here isn't kept apart from.
                    std::string names;
                    for (const int a : here)
                        if (std::ranges::any_of(here, [&](int b) { return a != b && !(apart(a, b) && apart(b, a)); }))
                            names += (names.empty() ? "" : ", ") + clock(a).name;
                    if (!names.empty())
                        found(Object::pin, pin_of(v), names);
                }
            }

            void ideal_clocks()
            {
                for (std::size_t c = 0; c < network_.clocks().size(); ++c)
                {
                    std::size_t sinks = 0, ideal = 0;
                    for (const ClockPoint &p : network_.points(static_cast<int>(c)))
                    {
                        sinks += p.sink;
                        ideal += p.sink && !p.propagated;
                    }
                    if (ideal)
                        found_clock(network_.clocks()[c].name, std::format("at {} of {}", ideal, count_of(sinks, "clock pin")));
                }
            }

            void generated()
            {
                for (const Clock &c : network_.clocks())
                {
                    if (!c.generated)
                        continue;
                    if (!c.valid)
                        found_clock(c.name, c.master < 0             ? "no edges: it has no master"
                                            : !clock(c.master).valid ? std::format("no edges: its master {} has none", clock(c.master).name)
                                                                     : "no edges: its options give none");
                    else if (c.master_vertex == graph::none || network_.point(c.master, c.master_vertex) < 0)
                        found_clock(c.name, std::format("its master {} doesn't get to its -source pin{}", clock(c.master).name,
                                                        c.master_vertex == graph::none ? "" : " " + name(c.master_vertex)));
                }
            }

            template <typename Fn>
            void each_delay(Fn fn) const
            {
                for (const sdc::CompiledConstraint *c : sdc_.of(le::ChangeKlass::StaIoDelay))
                    if (const le::StaIoDelayData *d = root_.get_sta_io_delay(le::StaIoDelayId{c->index, c->generation}))
                        for (const Index pin : c->targets.pins)
                            fn(pin, *d);
            }

            void ports_without_delay(bool output)
            {
                std::vector<std::uint8_t> has(n_.pins().size(), 0);
                each_delay([&](Index pin, const le::StaIoDelayData &d) { has[pin] |= d.output == output; });
                for (const Index port : n_.ports())
                {
                    const VertexId v = graph_.vertex(port, !output);
                    if (has[port] || arcs_.value(v) || arcs_.off(v) || network_.is_clock_source(v))
                        continue;
                    bool connected = false;
                    const auto edge = [&](EdgeId) { connected = true; };
                    if (output && graph_.vertices()[v].loads)
                        graph_.for_each_in(v, edge);
                    else if (!output && graph_.vertices()[v].drives)
                        graph_.for_each_out(v, edge);
                    if (connected)
                        found(Object::pin, port, "");
                }
            }

            void incomplete_delays()
            {
                // By pin, input or output, clock and its edge: the cases it is set
                // for, bit 2 * mm + rf.
                std::map<std::tuple<Index, bool, std::string, bool>, unsigned> set;
                each_delay(
                    [&](Index pin, const le::StaIoDelayData &d)
                    {
                        unsigned &cases = set[{pin, d.output, d.clock, d.clock_fall}];
                        for (int mm : {early, late})
                            for (int rf : {rise, fall})
                                if ((d.min_max == le::StaMinMax::BOTH || (d.min_max == le::StaMinMax::MAX) == (mm == late)) &&
                                    (d.rf == le::StaRiseFall::BOTH || (d.rf == le::StaRiseFall::RISE) == (rf == rise)))
                                    cases |= 1u << (2 * mm + rf);
                    });
                for (const auto &[of, cases] : set)
                {
                    const auto &[pin, output, clock, clock_fall] = of;
                    std::string missing;
                    for (int mm : {late, early})
                    {
                        // An input's late arrivals are for setup; so is an output's -max.
                        const unsigned lacks = ~(cases >> (2 * mm)) & 0b11;
                        if (!lacks || !(mm == late ? in_.setup : in_.hold))
                            continue;
                        missing += (missing.empty() ? "no " : ", no ") + std::string(mm == late ? "-max" : "-min") +
                                   (lacks == 0b11 ? "" : lacks == 1u << rise ? " -rise" : " -fall");
                    }
                    const char *what = output ? "output delay" : "input delay";
                    if (clock.empty())
                        found(Object::pin, pin, std::format("{} without a clock{}", what, missing.empty() ? "" : ", " + missing));
                    else if (!missing.empty())
                        found(Object::pin, pin, std::format("{} from {} {}: {}", what, clock, clock_fall ? "fall" : "rise", missing));
                }
            }

            void unchecked_endpoints()
            {
                const Arrivals &data = in_.slacks->arrivals();
                // Outputs with a delay, and whether one has a clock.
                std::map<Index, bool> outputs;
                each_delay(
                    [&](Index pin, const le::StaIoDelayData &d)
                    {
                        if (d.output)
                            outputs[pin] |= !d.clock.empty();
                    });
                for (VertexId v = 0; v < graph_.vertices().size(); ++v)
                {
                    std::vector<VertexId> related;
                    for (const std::uint32_t c : graph_.checks_at(v))
                        if (const auto is_late = data_check(c); is_late && (*is_late ? in_.setup : in_.hold))
                            if (const VertexId pin = graph_.checks()[c].related; !arcs_.value(pin) && std::ranges::find(related, pin) == related.end())
                                related.push_back(pin);
                    if (in_.slacks->gates_clock(v))
                        for (const ClockGate &g : network_.gates_at(v))
                            related.push_back(g.clock_pin);
                    const auto output = graph_.vertices()[v].loads ? outputs.find(pin_of(v)) : outputs.end();
                    if ((related.empty() && output == outputs.end()) || arcs_.value(v) || arcs_.off(v) || data.defines_clock(v))
                        continue;
                    bool checked = false;
                    in_.slacks->for_each_check(v, [&](const Check &) { checked = true; });
                    if (checked)
                        continue;
                    std::string why;
                    if (n_.pins()[pin_of(v)].net == netlist::none)
                        why = "not connected";
                    else if (!related.empty() && std::ranges::none_of(related, [&](VertexId r) { return clocked(r); }))
                        why = "no clock gets to " + name(related.front());
                    else if (related.empty() && !output->second)
                        why = "its output delay has no clock";
                    else if (std::ranges::none_of(data.at(v), [](const Arrival &a) { return Arrivals::tag(a.tag).clock >= 0; }))
                        why = "no data that a clock launches gets there";
                    else
                        why = "only false paths, or between clocks kept apart";
                    found(Object::pin, pin_of(v), std::move(why));
                }
            }

            void unexpanded()
            {
                const Arrivals &data = in_.slacks->arrivals();
                const std::size_t clocks = network_.clocks().size();
                const ClocksApart apart(root_, network_);
                // By [launching][capturing]: whether data goes between them.
                std::vector<std::uint8_t> meet(clocks * clocks, 0);
                const auto capture = [&](VertexId v, int to)
                {
                    for (const Arrival &a : data.at(v))
                        if (const Tag tag = Arrivals::tag(a.tag); tag.clock >= 0)
                            meet[static_cast<std::size_t>(tag.clock) * clocks + static_cast<std::size_t>(to)] = 1;
                };
                for (VertexId v = 0; v < graph_.vertices().size(); ++v)
                    if (!data.at(v).empty())
                        for (const std::uint32_t c : graph_.checks_at(v))
                            if (data_check(c))
                                for (const ClockNetwork::At &at : network_.at(graph_.checks()[c].related))
                                    capture(v, at.clock);
                for (const ClockGate &g : network_.gates())
                    if (in_.slacks->gates_clock(g.enable_pin))
                        for (const ClockNetwork::At &at : network_.at(g.clock_pin))
                            capture(g.enable_pin, at.clock);
                each_delay(
                    [&](Index pin, const le::StaIoDelayData &d)
                    {
                        if (const int c = d.output ? network_.clock(d.clock) : -1; c >= 0)
                            capture(graph_.vertex(pin, false), c);
                    });
                for (int a = 0; a < static_cast<int>(clocks); ++a)
                    for (int b = a + 1; b < static_cast<int>(clocks); ++b)
                    {
                        const auto between = [&](int from, int to)
                        { return meet[static_cast<std::size_t>(from) * clocks + static_cast<std::size_t>(to)] && !apart(from, to); };
                        if (!clock(a).valid || !clock(b).valid || !(between(a, b) || between(b, a)))
                            continue;
                        const auto train = [&](int c) { return EdgeTrain{clock(c).waveform, rise, clock(c).period}; };
                        if (!relate(train(a), train(b), {}, in_.edge_limit).expanded || !relate(train(b), train(a), {}, in_.edge_limit).expanded)
                            found_clock(clock(a).name + ", " + clock(b).name, std::format("none within {} edges", in_.edge_limit));
                    }
            }

            void latches_in_series()
            {
                // Each clock edge that opens latches is a phase: which of them the
                // latches that a pin's data comes through share, 64 at a time.
                struct Latch
                {
                    VertexId data, output;
                    std::vector<std::size_t> phases; // sorted
                };
                std::vector<Latch> latches;
                for (EdgeId e = 0; e < graph_.edges().size(); ++e)
                {
                    const graph::Edge &edge = graph_.edges()[e];
                    if (edge.removed || !edge.latch_d_q || arcs_.disabled(e))
                        continue;
                    Latch latch{edge.from, edge.to, {}};
                    for (const LatchEnable &enable : latch_enables(graph_, e))
                        for (const ClockNetwork::At &at : network_.at(enable.pin))
                            for (int opens : {rise, fall})
                                if (clock(at.clock).valid && network_.points(at.clock)[static_cast<std::size_t>(at.point)].reaches(opens, enable.opening))
                                    latch.phases.push_back(2 * static_cast<std::size_t>(at.clock) + static_cast<std::size_t>(opens));
                    std::ranges::sort(latch.phases);
                    latches.push_back(std::move(latch));
                }
                std::map<Index, std::string> ends;
                std::vector<std::uint64_t> through(graph_.vertices().size());
                for (std::size_t first = 0; first < 2 * network_.clocks().size() && !latches.empty(); first += 64)
                {
                    std::ranges::fill(through, 0);
                    const auto bits = [&](const Latch &latch)
                    {
                        std::uint64_t out = 0;
                        for (const std::size_t phase : latch.phases)
                            if (phase >= first && phase < first + 64)
                                out |= std::uint64_t{1} << (phase - first);
                        return out;
                    };
                    for (const Latch &latch : latches)
                        through[latch.output] |= bits(latch);
                    for (std::uint32_t level = 0; level < graph_.level_count(); ++level)
                        for (const VertexId v : graph_.level_vertices(level))
                            if (through[v])
                                graph_.for_each_out(v,
                                                    [&](EdgeId e)
                                                    {
                                                        if (graph_.is_delay_edge(e) && network_.edge_kind(e) == ClockEdge::combinational)
                                                            through[graph_.edges()[e].to] |= through[v];
                                                    });
                    for (const Latch &latch : latches)
                        if (const std::uint64_t both = through[latch.data] & bits(latch))
                        {
                            const std::size_t phase = first + static_cast<std::size_t>(std::countr_zero(both));
                            ends.try_emplace(pin_of(latch.data), std::format("both open at {} {}", clock(static_cast<int>(phase / 2)).name, phase % 2 == rise ? "rise" : "fall"));
                        }
                }
                for (auto &[pin, why] : ends)
                    found(Object::pin, pin, std::move(why));
            }

            void loops()
            {
                for (const graph::LoopBreak &b : graph_.loop_breaks())
                {
                    const graph::Edge &edge = graph_.edges()[b.edge];
                    found(Object::pin, pin_of(edge.to), std::format("cut after {}, a loop of {}", name(edge.from), count_of(b.vertices.size(), "pin")));
                }
            }

            void black_boxes()
            {
                for (Index i = 0; i < n_.instances().size(); ++i)
                    if (n_.instances()[i].deleted())
                        continue;
                    else if (n_.instances()[i].black_box())
                        found(Object::cell, i, "no library has it");
                    else if (!in_.binding[early]->cells[i] || !in_.binding[late]->cells[i])
                        found(Object::cell, i, "not in the corner's libraries");
            }

            void nets_without_rc()
            {
                for (Index net = 0; net < n_.nets().size(); ++net)
                {
                    if (in_.delays->ideal(net) || (in_.delays->has_rc(net, early) && in_.delays->has_rc(net, late)))
                        continue;
                    bool driven = false, loaded = false;
                    for (const Index pin : n_.nets()[net].pins)
                    {
                        driven = driven || n_.pins()[pin].drives();
                        loaded = loaded || n_.pins()[pin].loads();
                    }
                    if (driven && loaded)
                        found(Object::net, net, "");
                }
            }

            // Its delays that nothing says the variation of, or else its checks.
            void cells_without_variation()
            {
                struct Exact
                {
                    std::string first;
                    std::size_t more = 0;
                };
                std::map<Index, Exact> cells;
                const auto add = [&](VertexId from, VertexId to, const char *what)
                {
                    const Index cell = n_.pins()[pin_of(to)].instance;
                    if (const auto [at, added] = cells.try_emplace(cell); added)
                        at->second.first = std::format("{} from {} to {}", what, name(from), name(to));
                    else
                        ++at->second.more;
                };
                for (graph::EdgeId e = 0; e < graph_.edges().size() && in_.delays->varies(); ++e)
                    if (!graph_.edges()[e].removed && in_.delays->lacks_variation(e))
                        add(graph_.edges()[e].from, graph_.edges()[e].to, "the delay");
                for (std::uint32_t c = 0; c < graph_.checks().size() && in_.slacks; ++c)
                    if (in_.slacks->lacks_variation(c))
                        add(graph_.checks()[c].related, graph_.checks()[c].constrained, "the check");
                for (const auto &[cell, exact] : cells)
                    found(Object::cell, cell,
                          std::format("nothing says how {} varies{}", exact.first, exact.more ? std::format(", nor {} more", count_of(exact.more, "arc")) : ""));
            }

            void cells_without_currents()
            {
                std::map<Index, std::pair<graph::EdgeId, std::size_t>> cells; // the first such arc of each, and how many
                for (graph::EdgeId e = 0; e < graph_.edges().size(); ++e)
                    if (!graph_.edges()[e].removed && in_.delays->lacks_currents(e))
                        ++cells.try_emplace(n_.pins()[pin_of(graph_.edges()[e].from)].instance, e, 0).first->second.second;
                for (const auto &[cell, arcs] : cells)
                {
                    const graph::Edge &first = graph_.edges()[arcs.first];
                    found(Object::cell, cell,
                          std::format("its library has no output currents for {} to {}{}", name(first.from), name(first.to),
                                      arcs.second > 1 ? std::format(" and {} more", count_of(arcs.second - 1, "arc")) : ""));
                }
            }
        };
    }

    bool audit_possible(AuditKind kind, const AuditInputs &in)
    {
        switch (kind)
        {
        case AuditKind::endpoint_unchecked:
        case AuditKind::clocks_unexpanded:
            return in.slacks != nullptr;
        case AuditKind::net_without_rc:
        case AuditKind::cell_without_currents:
        case AuditKind::cell_without_variation:
            return in.delays != nullptr;
        case AuditKind::level_shifter_missing:
        case AuditKind::level_shifter_wrong:
        case AuditKind::isolation_missing:
        case AuditKind::always_on_switched:
        case AuditKind::supply_mismatch:
            return in.supplies != nullptr;
        case AuditKind::other_voltage:
            return in.supplies != nullptr && in.at_voltages;
        default:
            return true;
        }
    }

    std::vector<Finding> audit(AuditKind kind, const le::Root &root, const AuditInputs &in) { return Auditor(kind, root, in).run(); }
}
