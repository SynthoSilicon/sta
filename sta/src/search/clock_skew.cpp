#include "search/clock_skew.hpp"

#include <algorithm>

namespace sta::search
{
    using delaycalc::early;
    using delaycalc::fall;
    using delaycalc::late;
    using delaycalc::rise;
    using graph::EdgeId;
    using graph::VertexId;

    ClockTriggers::ClockTriggers(const ClockNetwork &network)
    {
        const graph::TimingGraph &graph = network.graph();
        const ModeArcs &arcs = *network.arcs_ptr();
        const auto &instances = graph.netlist().instances();
        launch.assign(graph.vertices().size(), 0);
        capture[early] = capture[late] = launch;
        using T = le::LibertyTimingType;
        for (EdgeId e = 0; e < graph.edges().size(); ++e)
            if (const graph::Edge &edge = graph.edges()[e]; !edge.removed && network.edge_kind(e) == ClockEdge::sequential)
                launch[edge.from] |= instances[graph.netlist().pins()[graph.vertices()[edge.from].pin].instance].shape->arcs[static_cast<std::size_t>(edge.arc)].timing_type ==
                                             T::RISING_EDGE
                                         ? 1u << rise
                                         : 1u << fall;
        for (std::uint32_t c = 0; c < graph.checks().size(); ++c)
        {
            const graph::CheckArc &check = graph.checks()[c];
            if (check.related == graph::none || arcs.check_disabled(c))
                continue;
            const auto mark = [&](int mm, unsigned bits) { capture[mm][check.related] |= static_cast<std::uint8_t>(bits); };
            switch (instances[check.instance].shape->arcs[static_cast<std::size_t>(check.arc)].timing_type)
            {
            case T::SETUP_RISING:
            case T::RECOVERY_RISING:
                mark(late, 1u << rise);
                break;
            case T::SETUP_FALLING:
            case T::RECOVERY_FALLING:
                mark(late, 1u << fall);
                break;
            case T::HOLD_RISING:
            case T::REMOVAL_RISING:
                mark(early, 1u << rise);
                break;
            case T::HOLD_FALLING:
            case T::REMOVAL_FALLING:
                mark(early, 1u << fall);
                break;
            default:
                break;
            }
        }
    }

    std::vector<ClockSink> clock_sinks(const ClockArrivals &arrivals, const ClockTriggers &triggers, int clock, int edge)
    {
        std::vector<ClockSink> out;
        const std::span<const ClockPoint> points = arrivals.network().points(clock);
        for (int p = 0; p < static_cast<int>(points.size()); ++p)
        {
            const ClockPoint &point = points[static_cast<std::size_t>(p)];
            if (!point.sink)
                continue;
            for (const int rf : {rise, fall})
                if (point.reaches(edge, rf) && triggers.any(point.vertex, rf))
                    if (const ClockSink sink{point.vertex, p, rf, arrivals.arrival(clock, p, early, edge, rf), arrivals.arrival(clock, p, late, edge, rf)};
                        sink.early == sink.early && sink.late == sink.late)
                        out.push_back(sink);
        }
        return out;
    }

    std::size_t pin_count(const std::vector<ClockSink> &sinks)
    {
        std::vector<VertexId> pins;
        for (const ClockSink &sink : sinks)
            pins.push_back(sink.vertex);
        std::ranges::sort(pins);
        return static_cast<std::size_t>(std::ranges::unique(pins).begin() - pins.begin());
    }
}
