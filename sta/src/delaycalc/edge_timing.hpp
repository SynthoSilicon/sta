#pragma once
// One delay edge's timing from its ends' slews, wire and arc: for a
// DelayCalc while it is worked out, and for a WhatIf, which has some of them
// otherwise. Included by those two only.
//
// A source `s` of the functions here has DelayCalc's members of the same names.

#include "delaycalc/current_source.hpp"
#include "delaycalc/delay_calc.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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

    /// @brief A receiver's capacitance (F) until its input passes the delay threshold ([0]) and after it
    /// ([1]), at an input slew: its arcs' receiver tables, else its pin's; of several, the largest late and
    /// the smallest early. NaN where it has none.
    template <typename Source>
    std::array<double, 2> receiver_capacitance(const Source &s, graph::VertexId to, const le::liberty::CompiledPin &pin, int mm, int rf, double slew)
    {
        using K = le::LibertyTableKind;
        const graph::TimingGraph &graph = s.graph();
        const K kinds[2] = {rf == rise ? K::RECEIVER_CAPACITANCE1_RISE : K::RECEIVER_CAPACITANCE1_FALL,
                            rf == rise ? K::RECEIVER_CAPACITANCE2_RISE : K::RECEIVER_CAPACITANCE2_FALL};
        std::array<double, 2> out{no_value, no_value};
        le::liberty::TableArgs args;
        args.input_transition = s.thresholds(mm, graph.netlist().pins()[graph.vertices()[to].pin].instance).to_table(slew, rf);
        graph.for_each_out(to,
                           [&](graph::EdgeId e)
                           {
                               const le::liberty::CompiledArc *arc = graph.edges()[e].kind == graph::EdgeKind::cell ? s.arc(e, mm) : nullptr;
                               if (!arc)
                                   return;
                               const le::liberty::CompiledTable *tables[2] = {arc->table(kinds[0]), arc->table(kinds[1])};
                               if (!tables[0] || !tables[1])
                                   return;
                               const int out_rf = arc->timing_sense == le::LibertyTimingSense::NEGATIVE_UNATE ? 1 - rf : rf;
                               args.output_load = s.load(graph.edges()[e].to, mm, out_rf);
                               for (int part : {0, 1})
                                   merge(out[part], tables[part]->lookup(args), mm);
                           });
        if (out[0] != out[0])
            for (const le::liberty::CompiledTable &table : pin.receiver_tables)
                for (int part : {0, 1})
                    if (table.kind() == kinds[part])
                        merge(out[part], table.lookup(args), mm);
        return out;
    }

    /// @brief What the receivers on a driver's net have more than their pins' capacitances, in the net's
    /// admittance, before and after they pass their delay thresholds, for a driver that switches with `slew`.
    struct ReceiverChange
    {
        parasitics::Admittance more[2];
        bool any = false;
    };
    template <typename Source>
    ReceiverChange receiver_change(const Source &s, graph::VertexId driver, int mm, int rf, double slew)
    {
        const graph::TimingGraph &graph = s.graph();
        const netlist::FlatNetlist &n = graph.netlist();
        ReceiverChange out;
        if (const netlist::Index net = n.pins()[graph.vertices()[driver].pin].net; net == netlist::none || s.pins_in_wire(net, mm, rf))
            return out;
        graph.for_each_out(driver,
                           [&](graph::EdgeId e)
                           {
                               if (graph.edges()[e].kind != graph::EdgeKind::net)
                                   return;
                               const graph::VertexId to = graph.edges()[e].to;
                               const netlist::Index at = graph.vertices()[to].pin;
                               const le::liberty::CompiledPin *pin = s.lib_pin(at, mm);
                               if (!pin)
                                   return;
                               const WireMoments *wire = s.wire(e, mm, rf);
                               double here = slew;
                               if (wire)
                               {
                                   // The wire's own transition is as wide as its impulse response,
                                   // and adds to the driver's by the root of their squares.
                                   const Thresholds &th = s.thresholds(mm, n.pins()[at].instance);
                                   const double l = slew_start(th, rf), h = slew_end(th, rf), own = std::log((1 - l) / (1 - h)) / (h - l);
                                   here = std::sqrt(slew * slew + own * own * std::max(0.0, 2 * wire->m2 - wire->m1 * wire->m1));
                               }
                               if (const graph::NetCrossing *crossing = s.crossing(e, mm))
                                   here *= crossing->ratio;
                               const auto farads = receiver_capacitance(s, to, *pin, mm, rf, here);
                               for (int part : {0, 1})
                               {
                                   if (farads[part] != farads[part])
                                       continue;
                                   // A capacitance behind a wire of response H is in the
                                   // driver's admittance as s·c·H², H = 1 - m1·s + m2·s².
                                   const double c = std::max(0.0, farads[part]) - (rf == rise ? pin->rise_capacitance : pin->fall_capacitance);
                                   const double m1 = wire ? wire->m1 : 0, m2 = wire ? wire->m2 : 0;
                                   out.any = true;
                                   out.more[part].y1 += c;
                                   out.more[part].y2 -= 2 * m1 * c;
                                   out.more[part].y3 += (m1 * m1 + 2 * m2) * c;
                               }
                           });
        return out;
    }

    /// @brief One arc's timing into what `driver` drives: from its library's currents where it has
    /// them and they are asked for, else from its tables. `wave`: gets the waveform, from currents only.
    template <typename Source>
    std::optional<LoadedArcDelay> cell_timing(const Source &s, const le::liberty::CompiledArc &arc, const Thresholds &th, graph::VertexId driver, int mm, int in_rf,
                                              int out_rf, double slew, Wave *wave)
    {
        const parasitics::PiModel load = s.driver_load(driver, mm, out_rf);
        const CurrentTable *currents = s.currents(arc, out_rf);
        if (!currents)
            return arc_delay(arc, th, in_rf, out_rf, slew, load);
        const LoadedArcDelay first = arc_delay(*currents, th, in_rf, out_rf, slew, load, load, wave);
        const ReceiverChange receivers = receiver_change(s, driver, mm, out_rf, first.slew);
        if (!receivers.any)
            return first;
        LoadedArcDelay out = arc_delay(*currents, th, in_rf, out_rf, slew, with_more(load, receivers.more[0]), with_more(load, receivers.more[1]), wave);
        for (int part : {0, 1})
            out.receivers[part] = receivers.more[part].y1;
        out.converged = out.converged && first.converged;
        return out;
    }

    /// @brief A net edge's delay and slew on their own, for a driver that gives `slew`, with a
    /// waveform unless `wave` is null.
    template <typename Source>
    WireTiming net_timing(const Source &s, graph::EdgeId e, int mm, int rf, double slew, const Wave *wave, const Thresholds &driver, const Thresholds &load)
    {
        const LoadFractions at = load_fractions(load, rf, s.crossing(e, mm));
        return wave ? wire_timing(s.wire_model(e, mm, rf), *wave, at) : wire_timing(s.wire_model(e, mm, rf), slew, progress(driver.output[rf], rf), at);
    }

    /// @brief The output waveforms of a cell edge's cases.
    struct EdgeWaves
    {
        Wave of[2][2][2]; // [min_max][in_rf][out_rf]
    };

    /// @brief `passing`: the transitions
    /// the edge passes, as DelayCalc::passes() gives them. `vary(arc, thresholds, mm, in_rf, out_rf, input
    /// slew, LoadedArcDelay)` is called for each delay of a cell, unless it is null, and gives how much
    /// later its mean is (Variation::shift), which one that is given has in it. `waves`: gets
    /// the cell's waveforms, unless it is null.
    template <typename Source, typename Vary>
    EdgeTiming edge_timing(const Source &s, graph::EdgeId e, std::uint8_t passing, const Vary *vary, EdgeWaves *waves)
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
                    const WireTiming w = net_timing(s, e, mm, rf, s.slew(u, mm, rf), s.wave(u, mm, rf), drv, rcv);
                    t.delay[mm][rf][rf] = delay_of(w.delay, mm, rf) + (noise ? noise->delay[mm][rf] : 0.0);
                    t.slew[mm][rf][rf] = std::max(0.0, w.slew + (noise ? noise->slew[mm][rf] : 0.0));
                }
                continue;
            }
            const le::liberty::CompiledArc *arc = s.arc(e, mm);
            if (!arc || (s.options().disable_tristate && is_three_state(arc->timing_type)))
                continue;
            const Thresholds &th = s.thresholds(mm, from_inst);
            const Transitions tr = transitions(*arc);
            for (int out_rf : {rise, fall})
                for (int in_rf : {rise, fall})
                {
                    if (!tr.has[in_rf][out_rf] || !passes(in_rf, out_rf))
                        continue;
                    const double slew = s.slew(u, mm, in_rf);
                    if (auto r = cell_timing(s, *arc, th, v, mm, in_rf, out_rf, slew, waves ? &waves->of[mm][in_rf][out_rf] : nullptr))
                    {
                        t.delay[mm][in_rf][out_rf] = delay_of(r->delay, mm, out_rf);
                        t.slew[mm][in_rf][out_rf] = r->slew;
                        t.beyond = std::max(t.beyond, r->beyond);
                        t.unsettled = t.unsettled || !r->converged;
                        r->delay = t.delay[mm][in_rf][out_rf]; // a ratio is of the delay given
                        if (vary)
                            if (const double shift = (*vary)(*arc, th, mm, in_rf, out_rf, slew, *r); !given || given->value[mm][out_rf] != given->value[mm][out_rf])
                                t.delay[mm][in_rf][out_rf] += shift;
                    }
                }
        }
        return t;
    }

    /// @brief The waveforms that go with a driver's slews: each that of the case its slew is of.
    class WaveChoice
    {
    public:
        /// @brief A cell edge into the driver. `happens`: of its input's transitions, as DelayCalc has them.
        void add(const EdgeTiming &t, const EdgeWaves &waves, std::uint8_t happens)
        {
            for (int mm : {early, late})
                for (int i : {rise, fall})
                    for (int o : {rise, fall})
                    {
                        Candidate &c = of_[happens >> (2 * mm + i) & 1][mm][o];
                        const double before = c.slew;
                        merge(c.slew, t.slew[mm][i][o], mm);
                        if (c.slew == c.slew && c.slew != before)
                            c.wave = waves.of[mm][i][o];
                    }
        }
        /// @brief None when `slew` is none of theirs: it was given.
        Wave of(double slew, int mm, int rf) const
        {
            for (int happens : {1, 0})
                if (of_[happens][mm][rf].slew == slew)
                    return of_[happens][mm][rf].wave;
            return {};
        }

    private:
        struct Candidate
        {
            double slew = no_value;
            Wave wave;
        };
        Candidate of_[2][2][2];
    };

    /// @brief What a port gets from the arcs of the cell that drives it, for one transition.
    struct DrivingCellTiming
    {
        double delay = no_value; ///< NaN: it has no such arc
        double slew = no_value;
        std::size_t unsettled = 0; ///< effective capacitances that didn't settle
    };
    /// @brief The worst of them at the load of `port`.
    /// `vary(arc, thresholds, in_rf, input slew, LoadedArcDelay)` is called for each, and gives how much
    /// later its mean is.
    template <typename Source, typename Vary>
    DrivingCellTiming driving_cell_timing(const Source &s, const le::StaDrivingCellData &d, const DrivingPin &driver, graph::VertexId port, int mm, int rf, Vary vary)
    {
        const int from = d.from_pin.empty() ? -1 : driver.cell->pin(d.from_pin);
        const Thresholds t = Thresholds::of(driver.library);
        DrivingCellTiming out;
        for (const le::liberty::CompiledArc &arc : driver.cell->arcs)
        {
            if (arc.to_pin != driver.pin || graph::is_check(arc.timing_type) || (from >= 0 && arc.from_pin != from))
                continue;
            const Transitions tr = transitions(arc);
            for (int in_rf : {rise, fall})
            {
                if (!tr.has[in_rf][rf])
                    continue;
                const double input = s.transition_measure().to_canonical(in_rf == rise ? d.input_transition_rise : d.input_transition_fall, in_rf);
                if (const auto r = cell_timing(s, arc, t, port, mm, in_rf, rf, input, nullptr))
                {
                    merge(out.delay, r->delay + vary(arc, t, in_rf, input, *r), mm);
                    merge(out.slew, r->slew, mm);
                    out.unsettled += !r->converged;
                }
            }
        }
        return out;
    }
}
