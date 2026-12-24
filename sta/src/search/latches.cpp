#include "search/latches.hpp"

#include <algorithm>

namespace sta::search
{
    using delaycalc::fall;
    using delaycalc::rise;
    using graph::EdgeId;
    using graph::VertexId;

    std::vector<LatchEnable> latch_enables(const graph::TimingGraph &graph, EdgeId d_q)
    {
        const graph::Edge &through = graph.edges()[d_q];
        const auto checks = graph.checks_at(through.from);
        std::vector<LatchEnable> out;
        graph.for_each_in(through.to,
                          [&](EdgeId e)
                          {
                              if (clock_edge(graph, e) != ClockEdge::sequential)
                                  return;
                              const delaycalc::Transitions t = clock_transitions(graph, graph.edges()[e]);
                              const LatchEnable enable{graph.edges()[e].from, t.has[rise][rise] || t.has[rise][fall] ? rise : fall};
                              if (std::ranges::find(out, enable) == out.end())
                                  out.push_back(enable);
                          });
        const auto checked = [&](const LatchEnable &enable)
        { return std::ranges::any_of(checks, [&](std::uint32_t c) { return graph.checks()[c].related == enable.pin; }); };
        if (std::ranges::any_of(out, checked))
            std::erase_if(out, [&](const LatchEnable &enable) { return !checked(enable); });
        return out;
    }

    std::vector<LatchEnable> latch_enables_of(const graph::TimingGraph &graph, VertexId data)
    {
        std::vector<LatchEnable> out;
        graph.for_each_out(data,
                           [&](EdgeId e)
                           {
                               if (graph.edges()[e].latch_d_q)
                                   for (const LatchEnable &enable : latch_enables(graph, e))
                                       if (std::ranges::find(out, enable) == out.end())
                                           out.push_back(enable);
                           });
        return out;
    }

    int opening_edge(const ClockPoint &enable, int closes, int opening)
    {
        if (enable.reaches(1 - closes, opening))
            return 1 - closes;
        return enable.reaches(closes, opening) ? closes : -1;
    }
}
