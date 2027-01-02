#include "delaycalc/explain.hpp"

namespace sta::delaycalc
{
    CellCase cell_case(const DelayCalc &delays, graph::EdgeId e, int mm, int in_rf, int out_rf, std::optional<double> in_slew)
    {
        const graph::TimingGraph &graph = delays.graph();
        const graph::Edge &edge = graph.edges()[e];
        const le::liberty::CompiledArc &arc = *delays.arc(e, mm);
        const Thresholds &th = delays.thresholds(mm, graph.netlist().pins()[graph.vertices()[edge.from].pin].instance);
        CellCase out{.in_slew = in_slew ? *in_slew : delays.slew(edge.from, mm, in_rf), .load = delays.driver_load(edge.to, mm, out_rf)};
        out.result = delays.cell_case(e, mm, in_rf, out_rf, out.in_slew).value();
        out.driver_ohms = driver_resistance(arc, th, in_rf, out_rf, out.in_slew, out.result.ceff_slew);
        return out;
    }
}
