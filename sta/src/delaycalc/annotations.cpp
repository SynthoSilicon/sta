#include "delaycalc/annotations.hpp"

#include "delaycalc/nldm.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <string>

namespace sta::delaycalc
{
    namespace
    {
        using graph::EdgeId;
        using graph::VertexId;
        using netlist::Index;

        constexpr double unset = std::numeric_limits<double>::quiet_NaN();

        bool applies(le::StaRiseFall rf, int r) { return rf == le::StaRiseFall::BOTH || (rf == le::StaRiseFall::RISE) == (r == rise); }
        bool applies(le::StaMinMax mm, int m) { return mm == le::StaMinMax::BOTH || (mm == le::StaMinMax::MAX) == (m == late); }

        // The check that an arc of this type is, on its setup or its hold side.
        std::optional<le::StaLibraryCheck> check_of(le::LibertyTimingType type, int mm)
        {
            using T = le::LibertyTimingType;
            using C = le::StaLibraryCheck;
            const auto only = [mm](int side, C check) { return side == mm ? std::optional(check) : std::nullopt; };
            switch (type)
            {
            case T::SETUP_RISING:
            case T::SETUP_FALLING:
            case T::NON_SEQ_SETUP_RISING:
            case T::NON_SEQ_SETUP_FALLING:
                return only(late, C::SETUP);
            case T::HOLD_RISING:
            case T::HOLD_FALLING:
            case T::NON_SEQ_HOLD_RISING:
            case T::NON_SEQ_HOLD_FALLING:
                return only(early, C::HOLD);
            case T::RECOVERY_RISING:
            case T::RECOVERY_FALLING:
                return only(late, C::RECOVERY);
            case T::REMOVAL_RISING:
            case T::REMOVAL_FALLING:
                return only(early, C::REMOVAL);
            case T::NOCHANGE_HIGH_HIGH:
            case T::NOCHANGE_HIGH_LOW:
            case T::NOCHANGE_LOW_HIGH:
            case T::NOCHANGE_LOW_LOW:
                return mm == late ? C::NOCHANGE_SETUP : C::NOCHANGE_HOLD;
            default:
                return std::nullopt;
            }
        }

        using Table = double[2][2];

        class Reader
        {
        public:
            Reader(const le::Root &root, const graph::TimingGraph &graph, std::string scenario, util::MessageLog *messages)
                : root_(root), graph_(graph), n_(graph.netlist()), scenario_(std::move(scenario)), messages_(messages)
            {
            }

            void delay(const le::StaAnnotatedDelayData &d)
            {
                const Index from = pin(d.from, d.from_port), to = pin(d.to, d.to_port);
                bool found = false;
                if (from != netlist::none && to != netlist::none)
                    graph_.for_each_in(graph_.vertex(to, d.kind == le::StaArcKind::CELL),
                                       [&](EdgeId e)
                                       {
                                           const graph::Edge &edge = graph_.edges()[e];
                                           if ((edge.kind == graph::EdgeKind::cell) != (d.kind == le::StaArcKind::CELL) || graph_.vertices()[edge.from].pin != from)
                                               return;
                                           found = true;
                                           for (int mm : {early, late})
                                               if (applies(d.min_max, mm))
                                                   give(delays_, e, mm, d.rf, d.incremental, d.value);
                                       });
                if (!found)
                    lost("delay", name(d.from, d.from_port) + " to " + name(d.to, d.to_port));
            }

            void check(const le::StaAnnotatedCheckData &d)
            {
                const Index from = pin(d.from, {}), to = pin(d.to, {});
                bool found = false;
                if (from != netlist::none && to != netlist::none)
                    for (const std::uint32_t c : graph_.checks_at(graph_.vertex(to, false)))
                    {
                        const graph::CheckArc &arc = graph_.checks()[c];
                        if (arc.related == graph::none || graph_.vertices()[arc.related].pin != from)
                            continue;
                        const le::LibertyTimingType type = n_.instances()[arc.instance].shape->arcs[static_cast<std::size_t>(arc.arc)].timing_type;
                        for (int mm : {early, late})
                            if (check_of(type, mm) == d.check)
                            {
                                found = true;
                                give(checks_, c, mm, d.rf, d.incremental, d.value);
                            }
                    }
                if (!found)
                    lost("check", name(d.from, {}) + " to " + name(d.to, {}));
            }

            void transition(const le::StaAnnotatedTransitionData &d)
            {
                const Index at = pin(d.pin, d.port);
                if (at == netlist::none)
                    return lost("transition", name(d.pin, d.port));
                for (const bool driver : {false, true})
                {
                    Annotations::Transition &t = transitions_.try_emplace(graph_.vertex(at, driver), Annotations::Transition{.value = {{unset, unset}, {unset, unset}}}).first->second;
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                            if (applies(d.min_max, mm) && applies(d.rf, rf))
                                t.value[mm][rf] = d.value;
                }
            }

            std::shared_ptr<const Annotations> finish()
            {
                if (lost_ && messages_)
                    messages_->report("STA-DLY-009", util::Severity::warning,
                                      std::format("scenario {}: {} annotation(s) are of nothing that is timed now, first {}; they are left out", scenario_, lost_, first_));
                if (delays_.empty() && checks_.empty() && transitions_.empty())
                    return nullptr;
                auto out = std::make_shared<Annotations>();
                for (auto &[id, given] : delays_)
                    out->delays.push_back(given);
                for (auto &[id, given] : checks_)
                    out->checks.push_back(given);
                for (auto &[vertex, t] : transitions_)
                {
                    t.vertex = vertex;
                    out->transitions.push_back(t);
                }
                return out;
            }

        private:
            const le::Root &root_;
            const graph::TimingGraph &graph_;
            const netlist::FlatNetlist &n_;
            std::string scenario_;
            util::MessageLog *messages_;
            std::map<std::uint32_t, Annotations::Given> delays_, checks_;
            std::map<VertexId, Annotations::Transition> transitions_;
            std::size_t lost_ = 0;
            std::string first_;

            void give(std::map<std::uint32_t, Annotations::Given> &in, std::uint32_t id, int mm, le::StaRiseFall transition, bool incremental, double value)
            {
                Annotations::Given &g = in.try_emplace(id, Annotations::Given{.id = id, .value = {{unset, unset}, {unset, unset}}}).first->second;
                for (int rf : {rise, fall})
                    if (applies(transition, rf))
                    {
                        if (incremental)
                            g.added[mm][rf] += value;
                        else
                            g.value[mm][rf] = value;
                    }
            }

            Index pin(const le::OccurrenceOf<le::PinId> &pin, le::PortId port) const
            {
                return pin.id.valid() ? n_.pin(pin) : port.valid() ? n_.port(port) : netlist::none;
            }
            std::string name(const le::OccurrenceOf<le::PinId> &pin, le::PortId port) const
            {
                if (const le::PortData *p = port.valid() ? root_.get_port(port) : nullptr)
                    return p->name;
                const le::PinData *p = pin.id.valid() ? root_.get_pin(pin.id) : nullptr;
                const le::InstanceData *instance = p ? root_.get_instance(p->instance) : nullptr;
                if (!instance)
                    return "a deleted pin";
                std::string out;
                for (const le::InstanceId id : pin.occurrence.path)
                    if (const le::InstanceData *block = root_.get_instance(id))
                        out += block->name + "/";
                return out + instance->name + "/" + p->name;
            }

            void lost(std::string_view what, const std::string &where)
            {
                if (lost_++ == 0)
                    first_ = std::format("a {} of {}", what, where);
            }
        };
    }

    const Annotations::Given *Annotations::find(const std::vector<Given> &in, std::uint32_t id)
    {
        const auto it = std::ranges::lower_bound(in, id, {}, &Given::id);
        return it != in.end() && it->id == id ? &*it : nullptr;
    }

    double Annotations::transition(graph::VertexId v, int mm, int rf) const
    {
        const auto it = std::ranges::lower_bound(transitions, v, {}, &Transition::vertex);
        return it != transitions.end() && it->vertex == v ? it->value[mm][rf] : unset;
    }

    std::shared_ptr<const Annotations> Annotations::read(const le::Root &root, le::StaScenarioId scenario, const graph::TimingGraph &graph,
                                                         util::MessageLog *messages)
    {
        const auto &delays = root.get_sta_scenario_annotated_delays(scenario);
        const auto &transitions = root.get_sta_scenario_annotated_transitions(scenario);
        const auto &checks = root.get_sta_scenario_annotated_checks(scenario);
        const le::StaScenarioData *s = root.get_sta_scenario(scenario);
        if (!s || (delays.empty() && transitions.empty() && checks.empty()))
            return nullptr;
        Reader reader(root, graph, s->name, messages);
        for (const auto id : delays)
            reader.delay(*root.get_sta_annotated_delay(id));
        for (const auto id : transitions)
            reader.transition(*root.get_sta_annotated_transition(id));
        for (const auto id : checks)
            reader.check(*root.get_sta_annotated_check(id));
        return reader.finish();
    }
}
