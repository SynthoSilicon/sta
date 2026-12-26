#pragma once
// One delay edge's timing from its ends' slews, wire and arc: for a
// DelayCalc while it is worked out, and for a WhatIf, which has some of them
// otherwise. Included by those two only.

#include "delaycalc/delay_calc.hpp"

#include <algorithm>
#include <span>

namespace sta::delaycalc
{
    /// @brief Keeps the worse of two values: the later late, the earlier early; NaN is none.
    inline void merge(double &into, double value, int mm)
    {
        if (value != value)
            return;
        if (into != into)
            into = value;
        else
            into = mm == late ? std::max(into, value) : std::min(into, value);
    }

    inline EdgeTiming no_timing()
    {
        EdgeTiming t;
        std::ranges::fill(std::span(&t.delay[0][0][0], 8), no_value);
        std::ranges::fill(std::span(&t.slew[0][0][0], 8), no_value);
        return t;
    }

    /// @brief `s` has DelayCalc's members of the same names. `passing`: the transitions
    /// the edge passes, as DelayCalc::passes() gives them. `vary(arc, thresholds, mm, in_rf, out_rf, input
    /// slew, LoadedArcDelay)` is called for each delay of a cell, unless it is null.
    template <typename Source, typename Vary>
    EdgeTiming edge_timing(const Source &s, graph::EdgeId e, std::uint8_t passing, const Vary *vary)
    {
        const graph::TimingGraph &graph = s.graph();
        const netlist::FlatNetlist &n = graph.netlist();
        const graph::Edge &edge = graph.edges()[e];
        const graph::VertexId u = edge.from, v = edge.to;
        EdgeTiming t = no_timing();
        const CrosstalkDelta *noise = edge.kind == graph::EdgeKind::net ? s.crosstalk(e) : nullptr;
        const Overrides::Given *given = s.overrides() ? s.overrides()->delay(e) : nullptr;
        // An overridden delay instead of the calculated one.
        const auto delay_of = [given](double calculated, int mm, int rf)
        { return given && given->value[mm][rf] == given->value[mm][rf] ? given->value[mm][rf] : calculated; };
        const auto passes = [passing](int in_rf, int out_rf) { return (passing >> (2 * in_rf + out_rf) & 1) != 0; };
        const netlist::Index from_inst = n.pins()[graph.vertices()[u].pin].instance;
        for (int mm : {early, late})
        {
            if (edge.kind == graph::EdgeKind::net)
            {
                const netlist::Index net = n.pins()[graph.vertices()[v].pin].net;
                const netlist::Index to_inst = n.pins()[graph.vertices()[v].pin].instance;
                const Thresholds &drv = s.thresholds(mm, from_inst), &rcv = s.thresholds(mm, to_inst);
                for (int rf : {rise, fall})
                {
                    if (!passes(rf, rf))
                        continue;
                    if (net != netlist::none && s.ideal(net))
                    {
                        t.delay[mm][rf][rf] = delay_of(0, mm, rf);
                        t.slew[mm][rf][rf] = s.ideal_slew(net, mm, rf);
                        continue;
                    }
                    // From the driver's threshold to the receiver's.
                    const WireTiming w = wire_timing(s.wire_model(e, mm, rf), s.slew(u, mm, rf), progress(drv.output[rf], rf), load_fractions(rcv, rf));
                    t.delay[mm][rf][rf] = delay_of(w.delay, mm, rf) + (noise ? noise->delay[mm][rf] : 0.0);
                    t.slew[mm][rf][rf] = std::max(0.0, w.slew + (noise ? noise->slew[mm][rf] : 0.0));
                }
                continue;
            }
            const liberty::CompiledArc *arc = s.arc(e, mm);
            if (!arc || (s.options().disable_tristate && is_three_state(arc->timing_type)))
                continue;
            const Thresholds &th = s.thresholds(mm, from_inst);
            const Transitions tr = transitions(*arc);
            for (int out_rf : {rise, fall})
            {
                const parasitics::PiModel load = s.driver_load(v, mm, out_rf);
                for (int in_rf : {rise, fall})
                {
                    if (!tr.has[in_rf][out_rf] || !passes(in_rf, out_rf))
                        continue;
                    const double slew = s.slew(u, mm, in_rf);
                    if (auto r = arc_delay(*arc, th, in_rf, out_rf, slew, load))
                    {
                        t.delay[mm][in_rf][out_rf] = delay_of(r->delay, mm, out_rf);
                        t.slew[mm][in_rf][out_rf] = r->slew;
                        t.beyond = std::max(t.beyond, r->beyond);
                        t.unsettled = t.unsettled || !r->converged;
                        r->delay = t.delay[mm][in_rf][out_rf]; // a ratio is of the delay given
                        if (vary)
                            (*vary)(*arc, th, mm, in_rf, out_rf, slew, *r);
                    }
                }
            }
        }
        return t;
    }

    /// @brief What a port gets from the arcs of the cell that drives it, for one transition.
    struct DrivingCellTiming
    {
        double delay = no_value; ///< NaN: it has no such arc
        double slew = no_value;
        std::size_t unsettled = 0; ///< effective capacitances that didn't settle
    };
    /// @brief The worst of them at `load`. `measure`: DelayCalc::transition_measure().
    /// `vary(arc, thresholds, in_rf, input slew, LoadedArcDelay)` is called for each.
    template <typename Vary>
    DrivingCellTiming driving_cell_timing(const le::StaDrivingCellData &d, const DrivingPin &driver, const parasitics::PiModel &load, const Thresholds &measure,
                                          int mm, int rf, Vary vary)
    {
        const int from = d.from_pin.empty() ? -1 : driver.cell->pin(d.from_pin);
        const Thresholds t = Thresholds::of(driver.library);
        DrivingCellTiming out;
        for (const liberty::CompiledArc &arc : driver.cell->arcs)
        {
            if (arc.to_pin != driver.pin || graph::is_check(arc.timing_type) || (from >= 0 && arc.from_pin != from))
                continue;
            const Transitions tr = transitions(arc);
            for (int in_rf : {rise, fall})
            {
                if (!tr.has[in_rf][rf])
                    continue;
                const double input = measure.to_canonical(in_rf == rise ? d.input_transition_rise : d.input_transition_fall, in_rf);
                if (const auto r = arc_delay(arc, t, in_rf, rf, input, load))
                {
                    merge(out.delay, r->delay, mm);
                    merge(out.slew, r->slew, mm);
                    out.unsettled += !r->converged;
                    vary(arc, t, in_rf, input, *r);
                }
            }
        }
        return out;
    }
}
