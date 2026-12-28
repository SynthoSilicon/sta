#include "search/path_recalc.hpp"

#include "search/paths.hpp"

#include <algorithm>
#include <optional>

namespace sta::search
{
    using delaycalc::early;
    using delaycalc::late;

    namespace
    {
        bool is_set(double v) { return v == v; }
        // The one that gives more slack: the smaller for late data, the larger for early data.
        double better(double a, double b, int mm) { return mm == late ? std::min(a, b) : std::max(a, b); }
        // No worse than either.
        Spread least(const Spread &a, const Spread &b) { return {std::min(a.variance, b.variance), std::min(a.third, b.third)}; }
    }

    PathRecalc::PathRecalc(const Slacks &slacks)
        : slacks_(slacks), clocks_(slacks.arrivals().clocks()), derates_(clocks_.derates()), delays_(*clocks_.delays_ptr()), graph_(slacks.arrivals().graph()),
          binding_{slacks.inputs().binding[early].get(), slacks.inputs().binding[late].get()}, tables_(derates_.depth_tables()), nets_(tables_.net())
    {
    }

    Extent PathRecalc::extent(std::span<const PathPoint> points)
    {
        Extent out;
        leaves_.clear();
        for (const PathPoint &p : points)
        {
            const netlist::Index leaf = graph_.netlist().pins()[graph_.vertices()[p.vertex].pin].instance;
            if (leaves_.empty() || leaves_.back() != leaf)
                leaves_.push_back(leaf);
            if (p.edge != graph::none)
                out.depth += arc_depth(graph_, binding_, p.edge);
        }
        out.distance = derates_.extents().distance(leaves_);
        return out;
    }

    double PathRecalc::factor(const PathPoint &p, int mm, const Extent &extent)
    {
        if (graph_.edges()[p.edge].kind == graph::EdgeKind::net)
            return nets_.any() ? derates_.factor_at(p.edge, mm, p.rf, PathUse::data, nets_, extent) : p.derate;
        const netlist::Index leaf = graph_.netlist().pins()[graph_.vertices()[p.vertex].pin].instance;
        const DepthTables::Choice &choice = tables_.cell({binding_[early]->cells[leaf], binding_[early]->libraries[leaf]}, {binding_[late]->cells[leaf], binding_[late]->libraries[leaf]}).first;
        return choice.any() ? derates_.factor_at(p.edge, mm, p.rf, PathUse::data, choice, extent) : p.derate;
    }

    void PathRecalc::time(std::span<PathPoint> points, int mm)
    {
        const Extent whole = derates_.by_depth() ? extent(points) : Extent{};
        const bool currents = delays_.options().currents;
        double saved = 0;
        Spread saved_spread;
        // Of the point before, where its slew isn't the graph's: the driver's waveform, if it has one.
        delaycalc::Wave wave;
        // How the slew of the point before varies on this path.
        const bool transitions = delays_.options().transitions;
        delaycalc::SlewVariation varies;
        if (transitions && !points.empty())
            varies = delays_.slew_variation(points[0].vertex, mm, points[0].rf);
        for (std::size_t i = 1; i < points.size(); ++i)
        {
            const PathPoint &from = points[i - 1];
            PathPoint &p = points[i];
            if (p.edge == graph::none)
            {
                wave.given = false;
                varies = delays_.slew_variation(p.vertex, mm, p.rf);
                continue;
            }
            const delaycalc::EdgeTiming &graph_timing = delays_.edge(p.edge);
            const double graph_delay = graph_timing.delay[mm][from.rf][p.rf], graph_slew = delays_.slew(p.vertex, mm, p.rf);
            const bool net = graph_.edges()[p.edge].kind == graph::EdgeKind::net;
            const bool ideal = net && delays_.ideal(graph_.netlist().pins()[graph_.vertices()[p.vertex].pin].net);
            const bool same_slew = from.slew == delays_.slew(from.vertex, mm, from.rf);
            double delay = graph_delay, slew = graph_timing.slew[mm][from.rf][p.rf];
            const Spread graph_spread = derates_.spread(delays_, p.edge, mm, from.rf, p.rf, PathUse::data);
            Spread spread = graph_spread;
            delaycalc::Wave next;
            // (With the graph's slew at its input an edge has the graph's delay; only its
            // waveform isn't kept unless it is the pin's.)
            if (!ideal && (!same_slew || (!net && currents && slew != graph_slew)))
            {
                std::optional<double> own;
                if (net)
                {
                    const delaycalc::Wave *shape = wave.given ? &wave : same_slew ? delays_.wave(from.vertex, mm, from.rf) : nullptr;
                    const delaycalc::WireTiming w = delays_.net_case(p.edge, mm, p.rf, from.slew, delays_.wire(p.edge, mm, p.rf) ? shape : nullptr);
                    const delaycalc::CrosstalkDelta *noise = delays_.crosstalk(p.edge);
                    own = w.delay + (noise ? noise->delay[mm][p.rf] : 0.0);
                    slew = std::max(0.0, w.slew + (noise ? noise->slew[mm][p.rf] : 0.0));
                }
                else if (const auto cell = delays_.cell_case(p.edge, mm, from.rf, p.rf, from.slew, currents ? &next : nullptr))
                {
                    const delaycalc::Variation variation = delays_.case_variation(p.edge, mm, from.rf, p.rf, from.slew, *cell);
                    own = cell->delay + variation.shift;
                    slew = cell->slew;
                    if (!same_slew && !transitions)
                        spread = least(spread, derates_.spread_of(variation, p.edge, mm, p.rf, PathUse::data));
                }
                const delaycalc::Overrides::Given *given = delays_.overrides() ? delays_.overrides()->delay(p.edge) : nullptr;
                if (own && !same_slew && !(given && is_set(given->value[mm][p.rf])))
                {
                    delay = better(*own, graph_delay, mm);
                    p.own = {.in_slew = from.slew, .delay = delay, .slew = slew};
                }
            }
            if (transitions)
            {
                const auto cell = net ? std::nullopt : delays_.cell_case(p.edge, mm, from.rf, p.rf, from.slew);
                const delaycalc::CarriedVariation own = net || cell ? delays_.carried_case(p.edge, mm, from.rf, p.rf, from.slew, cell ? &*cell : nullptr, varies) : delaycalc::CarriedVariation{};
                spread = least(spread, derates_.spread_of(own.delay, p.edge, mm, p.rf, PathUse::data));
                varies = delays_.slew_given(p.vertex, mm, p.rf) ? delaycalc::SlewVariation{} : own.slew;
            }
            // A slew that is given stays, and no other gets worse.
            p.slew = delays_.slew_given(p.vertex, mm, p.rf) ? graph_slew : better(slew, graph_slew, mm);
            wave = p.slew == slew && p.slew != graph_slew ? next : delaycalc::Wave{};

            double derated = derates_.delay_of(delays_, delay, p.edge, mm, p.rf, PathUse::data, p.derate);
            if (derates_.by_depth())
            {
                const double own_factor = factor(p, mm, whole);
                const double with_own = derates_.delay_of(delays_, delay, p.edge, mm, p.rf, PathUse::data, own_factor);
                if (better(with_own, derated, mm) != derated)
                {
                    derated = with_own;
                    p.derate = own_factor;
                }
            }
            const double before = derates_.delay(delays_, p.edge, mm, from.rf, p.rf, PathUse::data);
            const double gain = std::max(0.0, mm == late ? before - derated : derated - before);
            saved += gain;
            p.incr += mm == late ? -gain : gain;
            p.arrival += mm == late ? -saved : saved;
            const Spread less{std::min(p.incr_spread.variance, std::max(0.0, graph_spread.variance - spread.variance)), std::max(0.0, graph_spread.third - spread.third)};
            saved_spread += less;
            p.incr_spread = p.incr_spread - less;
            p.spread = {std::max(0.0, p.spread.variance - saved_spread.variance), p.spread.third - saved_spread.third};
        }
    }

    void PathRecalc::check(Check &check, const PathPoint &end) const
    {
        if (check.check == graph::none || end.slew == delays_.slew(end.vertex, check.mm, end.rf))
            return;
        const Slacks::LibraryCheck own = slacks_.library_check(check.check, check.mm, check.rf, check.clock_rf, end.slew);
        if (!is_set(own.value))
            return;
        check.value_spread = least(check.value_spread, own.spread);
        const double gain = std::max(0.0, check.value - own.value);
        check.value -= gain;
        if (check.mm == early)
        {
            check.required -= gain;
            return;
        }
        double required = check.required + gain;
        // What the data may borrow at most stays the limit.
        if (is_set(check.borrow_limit))
            required = std::max(check.required, std::min(required, check.opens + check.borrow_limit));
        check.limited += check.required + gain - required;
        check.required = required;
    }
}
