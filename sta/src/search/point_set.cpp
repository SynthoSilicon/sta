#include "search/point_set.hpp"

namespace sta::search
{
    bool launch_output(const graph::TimingGraph &graph, graph::VertexId v)
    {
        bool launched = false;
        graph.for_each_in(v, [&](graph::EdgeId e) { launched |= clock_edge(graph, e) == ClockEdge::sequential; });
        return launched;
    }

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
        for (const netlist::Index p : targets.pins)
            if (const graph::VertexId v = graph.vertex(p, true); launch_output(graph, v))
            {
                out.outputs.resize(graph.vertices().size());
                out.outputs[v] |= mask;
            }
        for (const std::string &name : targets.clocks)
            if (const int c = network.clock(name); c >= 0)
            {
                out.clocks.resize(network.clocks().size());
                out.clocks[static_cast<std::size_t>(c)] |= mask;
            }
        return out;
    }
}
