#include "search/point_set.hpp"

namespace sta::search
{
    PointSet PointSet::of(const ClockNetwork &network, const sdc::CompiledTargets &targets, le::StaRiseFall rf)
    {
        const std::uint8_t mask = rf_mask(rf);
        const graph::TimingGraph &graph = network.graph();
        PointSet out;
        each_target_vertex(graph, targets,
                           [&](graph::VertexId v)
                           {
                               out.vertices.resize(graph.vertices().size());
                               out.vertices[v] |= mask;
                           });
        for (const std::string &name : targets.clocks)
            if (const int c = network.clock(name); c >= 0)
            {
                out.clocks.resize(network.clocks().size());
                out.clocks[static_cast<std::size_t>(c)] |= mask;
            }
        return out;
    }
}
