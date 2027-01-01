#include "delaycalc/ceff.hpp"

#include "graph/timing_graph.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace sta::delaycalc
{
    double effective_capacitance(const parasitics::PiModel &load, double t)
    {
        const double tau = load.r * load.c_far;
        if (!(tau > 0))
            return load.total();
        const double u = std::max(t, 0.0) / tau;
        // c_far's voltage over the driver's: 1 - (1 - e^-u)/u.
        const double charged = u < 1e-4 ? u / 2 - u * u / 6 : 1 + std::expm1(-u) / u;
        return load.c_near + load.c_far * charged;
    }

    LoadFractions load_fractions(const Thresholds &t, int rf, const graph::NetCrossing *crossing)
    {
        LoadFractions out{.delay = progress(t.input[rf], rf), .lower = slew_start(t, rf), .upper = slew_end(t, rf)};
        if (!crossing)
            return out;
        // The load may ask for more than the driver swings: a transition is then measured as far as
        // it goes, short of the ends, which a wire never quite reaches.
        constexpr double end = 0.95, least = 0.1;
        const auto at = [&](double threshold) { return std::clamp(progress(crossing->of(threshold), rf), 1 - end, end); };
        out.delay = at(t.input[rf]);
        out.lower = at(rf == rise ? t.lower[rf] : t.upper[rf]);
        out.upper = at(rf == rise ? t.upper[rf] : t.lower[rf]);
        if (out.upper - out.lower < least)
        {
            out.lower = std::min(out.lower, end - least);
            out.upper = out.lower + least;
        }
        out.swing = crossing->ratio;
        return out;
    }

    bool switches(const Thresholds &load, int rf, const graph::NetCrossing &crossing)
    {
        const double at = crossing.of(load.input[rf]);
        return at > 0 && at < 1;
    }

    std::optional<LoadedArcDelay> arc_delay(const le::liberty::CompiledArc &arc, const Thresholds &th, int in_rf, int out_rf, double in_slew,
                                            const parasitics::PiModel &load)
    {
        const double total = load.total();
        auto at_total = arc_delay(arc, th, in_rf, out_rf, in_slew, total);
        if (!at_total)
            return std::nullopt;
        LoadedArcDelay out;
        static_cast<ArcDelay &>(out) = *at_total;
        out.ceff_delay = out.ceff_slew = total;
        const bool has_slew = arc.table(out_rf == rise ? le::LibertyTableKind::RISE_TRANSITION : le::LibertyTableKind::FALL_TRANSITION);
        if (!has_slew || !(load.r * load.c_far > 0))
            return out;
        const auto solve = [&](double fraction, double &ceff, int &iterations)
        {
            ArcDelay at = *at_total;
            bool first = true;
            const bool settled = settle(ceff, load.c_near, total, iterations,
                                        [&](double c)
                                        {
                                            if (!std::exchange(first, false))
                                                at = *arc_delay(arc, th, in_rf, out_rf, in_slew, c);
                                            return effective_capacitance(load, fraction * at.slew);
                                        });
            out.converged = out.converged && settled;
            return *arc_delay(arc, th, in_rf, out_rf, in_slew, ceff);
        };
        const ArcDelay delay = solve(progress(th.output[out_rf], out_rf), out.ceff_delay, out.iterations_delay);
        const ArcDelay slew = solve(slew_end(th, out_rf), out.ceff_slew, out.iterations_slew);
        out.delay = delay.delay;
        out.slew = slew.slew;
        out.beyond = std::max(delay.beyond, slew.beyond);
        return out;
    }

    double driver_resistance(const le::liberty::CompiledArc &arc, const Thresholds &th, int in_rf, int out_rf, double in_slew, double load)
    {
        const double step = 0.05 * load;
        const auto low = arc_delay(arc, th, in_rf, out_rf, in_slew, load - step), high = arc_delay(arc, th, in_rf, out_rf, in_slew, load + step);
        if (!low || !high || !(step > 0))
            return 0;
        // An RC charge takes R·C·ln((1 - start)/(1 - end)) between them.
        const double start = slew_start(th, out_rf), end = slew_end(th, out_rf);
        return std::max(0.0, (high->slew - low->slew) * (end - start) / (2 * step * std::log((1 - start) / (1 - end))));
    }
}
