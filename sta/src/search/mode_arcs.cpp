#include "search/mode_arcs.hpp"

#include "search/latches.hpp"

#include "delaycalc/nldm.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <set>
#include <unordered_map>

namespace sta::search
{
    namespace
    {
        using delaycalc::fall;
        using delaycalc::rise;
        using graph::EdgeId;
        using graph::VertexId;
        using netlist::Index;
        using T = le::LibertyTimingType;
        using Why = ArcCut::Why;

        bool is_combinational(T type) { return type == T::COMBINATIONAL || type == T::COMBINATIONAL_RISE || type == T::COMBINATIONAL_FALL; }

        constexpr Passes positive = pass_bit(rise, rise) | pass_bit(fall, fall);
        constexpr Passes negative = pass_bit(rise, fall) | pass_bit(fall, rise);
    }

    class ModeArcsBuilder
    {
    public:
        ModeArcsBuilder(const le::Root &root, const sdc::CompiledSdc *sdc, const graph::TimingGraph &graph, const netlist::LeafCells &leaves,
                        util::MessageLog *messages, bool preset_clear, const power::PowerState *power, ModeArcs &out, ArcCuts *cuts = nullptr)
            : root_(root), sdc_(sdc), graph_(graph), n_(graph.netlist()), leaves_(leaves), messages_(messages), preset_clear_(preset_clear), power_(power), out_(out), cuts_(cuts)
        {
        }

        void run()
        {
            if (cuts_)
                *cuts_ = {std::vector<ArcCut>(graph_.edges().size()), std::vector<ArcCut>(graph_.checks().size())};
            out_.values_.assign(graph_.vertices().size(), -1);
            out_.makes_.assign(graph_.vertices().size(), 0b11);
            forced_.assign(graph_.vertices().size(), 0);
            floating_.assign(graph_.vertices().size(), 0);
            touched_.assign(n_.instances().size(), 0);
            read_cases();
            read_power();
            find_ties();
            propagate();
            isolate();
            propagate();
            mask_edges();
            mask_checks();
            read_disables();
            out_.passes_ = std::make_shared<const std::vector<Passes>>(std::move(passes_));
        }

    private:
        const le::Root &root_;
        const sdc::CompiledSdc *sdc_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        const netlist::LeafCells &leaves_;
        util::MessageLog *messages_;
        const bool preset_clear_;
        const power::PowerState *const power_;
        ModeArcs &out_;
        ArcCuts *const cuts_; // null: not wanted
        std::vector<Passes> passes_;
        // The user set the vertex's case: what drives it doesn't count.
        std::vector<std::uint8_t> forced_;
        // An output its three_state condition turns off.
        std::vector<std::uint8_t> floating_;
        // Instances with a constant input.
        std::vector<std::uint8_t> touched_;
        std::vector<VertexId> work_;
        std::unordered_map<const le::liberty::CompiledArc *, std::optional<le::liberty::Function>> whens_;

        template <typename Fn>
        void each_vertex(Index pin, Fn fn) const
        {
            const VertexId load = graph_.vertex(pin, false), driver = graph_.vertex(pin, true);
            fn(load);
            if (driver != load)
                fn(driver);
        }

        void lost(const sdc::CompiledConstraint &c, std::string_view command, const std::vector<std::string> &objects)
        {
            if (!c.targets.unresolved || !messages_)
                return;
            std::string names;
            for (std::size_t i = 0; i < objects.size() && i < 5; ++i)
                names += (i ? ", " : "") + objects[i];
            if (objects.size() > 5)
                names += ", ...";
            messages_->report("STA-SRC-011", util::Severity::warning,
                              std::format("{} on {}: some of its objects are no longer in the design", command, names));
        }

        void set(VertexId v, bool value)
        {
            out_.values_[v] = value;
            out_.makes_[v] = 0;
            work_.push_back(v);
        }

        void read_cases()
        {
            if (!sdc_)
                return;
            for (const sdc::CompiledConstraint *c : sdc_->of(le::ChangeKlass::StaCaseAnalysis))
            {
                const le::StaCaseAnalysisData *d = root_.get_sta_case_analysis(le::StaCaseAnalysisId{c->index, c->generation});
                if (!d)
                    continue;
                lost(*c, d->logic ? "set_logic_*" : "set_case_analysis", d->objects);
                using V = le::StaCaseValue;
                for (Index pin : c->targets.pins)
                    each_vertex(pin,
                                [&](VertexId v)
                                {
                                    // The later command wins.
                                    forced_[v] = 1;
                                    out_.values_[v] = d->value == V::ZERO ? 0 : d->value == V::ONE ? 1 : -1;
                                    out_.makes_[v] = d->value == V::RISING ? 1u << rise : d->value == V::FALLING ? 1u << fall : d->value == V::DONT_CARE ? 0b11 : 0;
                                });
            }
            for (VertexId v = 0; v < forced_.size(); ++v)
                if (forced_[v] && out_.values_[v] >= 0)
                    work_.push_back(v);
        }

        // The enable's value that holds an isolation cell's output whatever its data is. The
        // strategy's sense is that of its signal, which can reach the cell through an inverter.
        static std::optional<bool> holding(const le::liberty::CompiledCell &cell, const std::string &enable)
        {
            for (const le::liberty::CompiledPin &out : cell.pins)
                if (out.function)
                    for (const bool value : {false, true})
                        if (out.function->evaluate([&](const std::string &name) { return name == enable ? std::optional<bool>(value) : std::nullopt; }))
                            return value;
            return std::nullopt;
        }

        // Pins without power.
        void read_power()
        {
            if (!power_ || !power_->any_off())
                return;
            const power::Supplies &supplies = *power_->supplies();
            out_.off_.assign(graph_.vertices().size(), 0);
            for (Index p = 0; p < n_.pins().size(); ++p)
                if (power_->off(supplies.rails(p)))
                    each_vertex(p,
                                [&](VertexId v)
                                {
                                    out_.off_[v] = ModeArcs::is_off;
                                    out_.values_[v] = -1; // whatever its case is
                                    out_.makes_[v] = 0;
                                    forced_[v] = 1;
                                });
        }

        // The isolation cells that hold the signals of pins without power. An enable that a constant
        // gets to has that one: what the user or the netlist says goes before the power state.
        void isolate()
        {
            if (!power_ || !power_->any_off())
                return;
            const power::Supplies &supplies = *power_->supplies();
            for (const power::Isolation &one : supplies.isolations())
            {
                if (one.source == netlist::none || !power_->off(supplies.rails(one.source)))
                    continue;
                const le::UpfIsolationData *strategy = root_.get_upf_isolation(one.strategy);
                const auto controls = strategy ? root_.get_upf_isolation_controls(one.strategy) : std::vector<le::UpfControlSignalId>();
                const le::liberty::CompiledCell *cell = n_.instances()[one.instance].shape;
                if (controls.empty() || !cell)
                    continue;
                const bool sense = root_.get_upf_control_signal(controls.front())->sense == le::UpfSense::HIGH;
                const netlist::FlatInstance &inst = n_.instances()[one.instance];
                for (Index p = inst.first_pin; p < inst.first_pin + inst.pin_count; ++p)
                    if (const int at = n_.pins()[p].lib_pin; at >= 0 && cell->pins[static_cast<std::size_t>(at)].isolation_cell_enable_pin)
                        if (const VertexId v = graph_.vertex(p, false); !forced_[v] && !out_.value(v))
                        {
                            forced_[v] = 1;
                            out_.off_[v] = ModeArcs::is_isolating;
                            set(v, holding(*cell, cell->pins[static_cast<std::size_t>(at)].name).value_or(sense));
                        }
            }
        }

        void find_ties()
        {
            for (Index i = 0; i < n_.instances().size(); ++i)
                if (const le::liberty::CompiledCell *cell = n_.instances()[i].shape)
                    if (std::ranges::any_of(cell->pins, [](const le::liberty::CompiledPin &p) { return p.function && p.function->variables().empty(); }))
                        evaluate(i);
        }

        // The value of an instance's pin by its library name (an internal
        // state such as IQ is no pin: unknown).
        std::optional<bool> pin_value(Index instance, const std::string &name) const
        {
            const netlist::FlatInstance &inst = n_.instances()[instance];
            const int lib_pin = inst.shape->pin(name);
            if (lib_pin >= 0)
                for (Index p = inst.first_pin; p < inst.first_pin + inst.pin_count; ++p)
                    if (n_.pins()[p].lib_pin == lib_pin)
                        return out_.value(graph_.vertex(p, false));
            return std::nullopt;
        }

        std::optional<bool> value(const le::liberty::Function &f, Index instance) const
        {
            return f.evaluate([&](const std::string &name) { return pin_value(instance, name); });
        }

        // An instance's outputs, from the constants at its inputs.
        void evaluate(Index i)
        {
            const netlist::FlatInstance &inst = n_.instances()[i];
            for (Index p = inst.first_pin; p < inst.first_pin + inst.pin_count; ++p)
            {
                const netlist::FlatPin &pin = n_.pins()[p];
                if (!pin.drives() || pin.lib_pin < 0)
                    continue;
                const VertexId v = graph_.vertex(p, true);
                if (forced_[v] || out_.values_[v] >= 0 || floating_[v])
                    continue;
                const le::liberty::CompiledPin &lp = inst.shape->pins[static_cast<std::size_t>(pin.lib_pin)];
                if (lp.three_state)
                {
                    const auto off = value(*lp.three_state, i);
                    if (off && *off)
                    {
                        floating_[v] = 1;
                        work_.push_back(v);
                    }
                    if (!off || *off)
                        continue;
                }
                if (lp.function)
                    if (const auto x = value(*lp.function, i))
                        set(v, *x);
            }
        }

        // A net's loads, once every driver that isn't turned off has the same
        // constant.
        void resolve(Index net)
        {
            std::optional<bool> value;
            for (Index p : n_.nets()[net].pins)
            {
                if (!n_.pins()[p].drives())
                    continue;
                const VertexId v = graph_.vertex(p, true);
                if (floating_[v])
                    continue;
                const auto x = out_.value(v);
                if (!x || (value && *value != *x))
                    return;
                value = x;
            }
            if (!value)
                return;
            for (Index p : n_.nets()[net].pins)
                if (n_.pins()[p].loads())
                    if (const VertexId v = graph_.vertex(p, false); !forced_[v] && out_.values_[v] < 0)
                        set(v, *value);
        }

        // Each vertex becomes constant at most once, and only when everything
        // that decides it is known, so the order doesn't matter.
        void propagate()
        {
            while (!work_.empty())
            {
                const VertexId v = work_.back();
                work_.pop_back();
                const graph::Vertex &vertex = graph_.vertices()[v];
                const netlist::FlatPin &pin = n_.pins()[vertex.pin];
                if (vertex.drives && pin.net != netlist::none)
                    resolve(pin.net);
                if (vertex.loads && !pin.is_port())
                {
                    touched_[pin.instance] = 1;
                    if (n_.instances()[pin.instance].shape)
                        evaluate(pin.instance);
                }
            }
        }

        const le::liberty::CompiledArc &arc(Index instance, int index) const
        {
            return n_.instances()[instance].shape->arcs[static_cast<std::size_t>(index)];
        }

        bool when_false(const le::liberty::CompiledArc &a, Index instance)
        {
            if (a.when.empty())
                return false;
            auto [it, added] = whens_.try_emplace(&a);
            if (added)
                if (auto parsed = le::liberty::Function::parse(a.when))
                    it->second = std::move(*parsed);
            if (!it->second)
                return false;
            const auto x = value(*it->second, instance);
            return x && !*x;
        }

        // What an arc passes given the constants at its cell's other inputs:
        // nothing when the output no longer follows its input (a mux's other
        // data input), one sense only where the constants decide it (an XOR).
        Passes sensitized(const le::liberty::CompiledArc &a, Index instance)
        {
            if (when_false(a, instance))
                return 0;
            if (!is_combinational(a.timing_type) || a.from_pin < 0 || a.to_pin < 0)
                return pass_all;
            const le::liberty::CompiledCell &cell = *n_.instances()[instance].shape;
            const le::liberty::CompiledPin &to = cell.pins[static_cast<std::size_t>(a.to_pin)];
            if (to.three_state)
                if (const auto off = value(*to.three_state, instance); off && *off)
                    return 0;
            constexpr std::size_t most = 12;
            const le::liberty::Function *f = to.function.get();
            const int from = f ? f->variable(cell.pins[static_cast<std::size_t>(a.from_pin)].name) : -1;
            if (from < 0 || f->variables().size() > 64)
                return pass_all;
            std::uint64_t known = 0;
            std::vector<int> unknown;
            for (int i = 0; i < static_cast<int>(f->variables().size()); ++i)
                if (i != from)
                {
                    const auto x = pin_value(instance, f->variables()[static_cast<std::size_t>(i)]);
                    if (!x)
                        unknown.push_back(i);
                    else if (*x)
                        known |= std::uint64_t(1) << i;
                }
            if (unknown.size() > most)
                return pass_all;
            Passes out = 0;
            for (std::uint64_t row = 0; row < (std::uint64_t(1) << unknown.size()) && out != pass_all; ++row)
            {
                std::uint64_t in = known;
                for (std::size_t i = 0; i < unknown.size(); ++i)
                    if (row >> i & 1)
                        in |= std::uint64_t(1) << unknown[i];
                const bool low = f->evaluate(in), high = f->evaluate(in | std::uint64_t(1) << from);
                if (low != high)
                    out |= high ? positive : negative;
            }
            // Where the library's own sense says otherwise, it wins.
            const delaycalc::Transitions t = delaycalc::transitions(a);
            Passes own = 0;
            for (int i : {rise, fall})
                for (int o : {rise, fall})
                    if (t.has[i][o])
                        own |= pass_bit(i, o);
            return out && !(out & own) ? pass_all : out;
        }

        void mask_edges()
        {
            const auto &edges = graph_.edges();
            passes_.assign(edges.size(), 0);
            for (EdgeId e = 0; e < edges.size(); ++e)
            {
                const graph::Edge &edge = edges[e];
                if (edge.removed)
                    continue;
                Passes p = edge.kind == graph::EdgeKind::net ? positive : pass_all;
                if (edge.kind == graph::EdgeKind::cell)
                {
                    const Index instance = n_.pins()[graph_.vertices()[edge.from].pin].instance;
                    const le::liberty::CompiledArc &a = arc(instance, edge.arc);
                    if (!preset_clear_ && (a.timing_type == T::PRESET || a.timing_type == T::CLEAR))
                    {
                        if (cuts_)
                            cuts_->edges[e].why = Why::preset_clear;
                        continue;
                    }
                    if (touched_[instance])
                        p = sensitized(a, instance);
                }
                for (int i : {rise, fall})
                    for (int o : {rise, fall})
                        if (!out_.makes(edge.from, i) || !out_.makes(edge.to, o))
                            p &= static_cast<Passes>(~pass_bit(i, o));
                passes_[e] = p;
                if (cuts_ && !p)
                    cuts_->edges[e] = blocked(edge.from, edge.to);
            }
        }

        // Why nothing passes between two vertices, but for the user's commands.
        ArcCut blocked(VertexId from, VertexId to) const
        {
            for (const VertexId v : {from, to})
                if (v != graph::none && out_.off(v))
                    return {.why = Why::off, .pin = v};
            for (const VertexId v : {from, to})
                if (v != graph::none && out_.value(v))
                    return {.why = Why::constant, .pin = v};
            return {.why = Why::condition};
        }

        void mask_checks()
        {
            const auto &checks = graph_.checks();
            out_.checks_.assign(checks.size(), 0);
            for (std::size_t i = 0; i < checks.size(); ++i)
            {
                const graph::CheckArc &c = checks[i];
                out_.checks_[i] = out_.off(c.constrained) || (c.related != graph::none && out_.off(c.related)) || out_.value(c.constrained) || (c.related != graph::none && out_.value(c.related)) ||
                                  (touched_[c.instance] && when_false(arc(c.instance, c.arc), c.instance));
                if (cuts_ && out_.checks_[i])
                    cuts_->checks[i] = blocked(c.related, c.constrained);
            }
        }

        // The arcs a set_disable_timing names: from and to pins (empty: any),
        // or every arc of one pin.
        struct Named
        {
            std::string from, to, pin;
            le::StaDisableTimingId by = {};
        };

        // The cell edges and checks of an instance whose arc `disables`.
        void disable_edge(EdgeId e, le::StaDisableTimingId by)
        {
            passes_[e] = 0;
            if (cuts_ && !graph_.edges()[e].removed)
                cuts_->edges[e] = {.why = Why::disabled, .by = by};
        }
        void disable_check(std::size_t c, le::StaDisableTimingId by)
        {
            out_.checks_[c] = 1;
            if (cuts_)
                cuts_->checks[c] = {.why = Why::disabled, .by = by};
        }
        template <typename Fn>
        void disable_arcs(Index instance, le::StaDisableTimingId by, Fn disables)
        {
            const netlist::FlatInstance &inst = n_.instances()[instance];
            if (!inst.shape)
                return;
            for (Index p = inst.first_pin; p < inst.first_pin + inst.pin_count; ++p)
            {
                const VertexId v = graph_.vertex(p, false);
                graph_.for_each_out(v,
                                    [&](EdgeId e)
                                    {
                                        const graph::Edge &edge = graph_.edges()[e];
                                        if (edge.kind == graph::EdgeKind::cell && disables(arc(instance, edge.arc)))
                                            disable_edge(e, by);
                                    });
                for (std::uint32_t c : graph_.checks_at(v))
                    if (disables(arc(instance, graph_.checks()[c].arc)))
                        disable_check(c, by);
            }
        }

        void read_disables()
        {
            if (!sdc_)
                return;
            std::map<VertexId, le::StaDisableTimingId> pins;
            // Library cells and pins, by cell name whichever library they were
            // named in: each corner's library has the cell under that name.
            std::unordered_map<std::string, std::vector<Named>> lib;
            for (const sdc::CompiledConstraint *c : sdc_->of(le::ChangeKlass::StaDisableTiming))
            {
                const le::StaDisableTimingId by{c->index, c->generation};
                const le::StaDisableTimingData *d = root_.get_sta_disable_timing(by);
                if (!d)
                    continue;
                lost(*c, "set_disable_timing", d->objects);
                out_.by_library_cell_ |= !d->lib_cells.empty() || !d->lib_pins.empty();
                for (Index pin : c->targets.pins)
                    each_vertex(pin, [&](VertexId v) { pins.try_emplace(v, by); });
                for (Index i : c->targets.instances)
                    disable_arcs(i, by, [&](const le::liberty::CompiledArc &a) { return names(a, i, {d->from_pin, d->to_pin, {}}); });
                for (const std::string &name : d->lib_cells)
                    lib[name.substr(name.rfind('/') + 1)].push_back({d->from_pin, d->to_pin, {}, by});
                for (const std::string &name : d->lib_pins)
                {
                    const std::size_t pin = name.rfind('/');
                    const std::string cell = name.substr(0, pin);
                    lib[cell.substr(cell.rfind('/') + 1)].push_back({{}, {}, name.substr(pin + 1), by});
                }
            }
            for (const auto &[v, by] : pins)
            {
                graph_.for_each_in(v, [&](EdgeId e) { disable_edge(e, by); });
                graph_.for_each_out(v, [&](EdgeId e) { disable_edge(e, by); });
                for (std::uint32_t c : graph_.checks_at(v))
                    disable_check(c, by);
            }
            if (!pins.empty())
                for (std::size_t i = 0; i < graph_.checks().size(); ++i)
                    if (const auto at = pins.find(graph_.checks()[i].related); at != pins.end())
                        disable_check(i, at->second);
            if (!lib.empty())
                for (Index i = 0; i < n_.instances().size(); ++i)
                    if (const le::liberty::CompiledCell *cell = leaves_.leaves[i].cell)
                        if (const auto found = lib.find(cell->name); found != lib.end())
                            for (const Named &l : found->second)
                                disable_arcs(i, l.by, [&](const le::liberty::CompiledArc &a) { return names(a, i, l); });
        }

        bool names(const le::liberty::CompiledArc &a, Index instance, const Named &l) const
        {
            const auto &pins = n_.instances()[instance].shape->pins;
            auto is = [&](int pin, const std::string &name) { return pin >= 0 && pins[static_cast<std::size_t>(pin)].name == name; };
            if (!l.pin.empty())
                return is(a.from_pin, l.pin) || is(a.to_pin, l.pin);
            return (l.from.empty() || is(a.from_pin, l.from)) && (l.to.empty() || is(a.to_pin, l.to));
        }
    };

    std::shared_ptr<const ModeArcs> ModeArcs::build(const le::Root &root, const sdc::CompiledSdc *sdc, const graph::TimingGraph &graph,
                                                    const netlist::LeafCells &leaves, util::MessageLog *messages, bool preset_clear, const power::PowerState *power)
    {
        auto out = std::make_shared<ModeArcs>();
        ModeArcsBuilder(root, sdc, graph, leaves, messages, preset_clear, power, *out).run();
        return out;
    }

    ArcCuts ModeArcs::cuts(const le::Root &root, const sdc::CompiledSdc *sdc, const graph::TimingGraph &graph, const netlist::LeafCells &leaves, bool preset_clear, const power::PowerState *power)
    {
        ArcCuts out;
        ModeArcs arcs;
        ModeArcsBuilder(root, sdc, graph, leaves, nullptr, preset_clear, power, arcs, &out).run();
        for (const graph::LoopBreak &loop : graph.loop_breaks())
            if (ArcCut &cut = out.edges[loop.edge]; cut.why == Why::none)
                cut.why = Why::loop;
        return out;
    }

    ModeGraph mode_graph(std::shared_ptr<const graph::TimingGraph> graph, std::shared_ptr<const ModeArcs> arcs)
    {
        std::vector<EdgeId> open;
        for (EdgeId e = 0; e < graph->edges().size(); ++e)
            if (const graph::Edge &edge = graph->edges()[e]; edge.latch_d_q && !edge.removed && !arcs->disabled(e) &&
                                                             std::ranges::any_of(latch_enables(*graph, e), [&](const LatchEnable &enable)
                                                                                 { return arcs->value(enable.pin) == (enable.opening == delaycalc::rise); }))
                open.push_back(e);
        if (graph->loop_breaks().empty() && open.empty())
            return {std::move(graph), std::move(arcs)};
        std::vector<std::uint8_t> disabled(graph->edges().size());
        for (EdgeId e = 0; e < disabled.size(); ++e)
            disabled[e] = arcs->disabled(e);
        auto own = std::make_shared<graph::TimingGraph>(*graph);
        for (EdgeId e : open)
            own->hold_open(e);
        own->levelize(disabled);
        const auto same = [](const graph::LoopBreak &a, const graph::LoopBreak &b) { return a.edge == b.edge; };
        if (open.empty() && std::ranges::equal(own->loop_breaks(), graph->loop_breaks(), same))
            return {std::move(graph), std::move(arcs)};
        return {std::move(own), std::move(arcs)};
    }
}
