#include "delaycalc/ceff.hpp"

#include <algorithm>
#include <cmath>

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

    std::optional<LoadedArcDelay> arc_delay(const liberty::CompiledArc &arc, const Thresholds &th, int in_rf, int out_rf, double in_slew,
                                            const parasitics::PiModel &load)
    {
        const double total = load.total();
        auto at_total = arc_delay(arc, th, in_rf, out_rf, in_slew, total);
        if (!at_total)
            return std::nullopt;
        LoadedArcDelay out{*at_total, total, total};
        const bool has_slew = arc.table(out_rf == rise ? le::LibertyTableKind::RISE_TRANSITION : le::LibertyTableKind::FALL_TRANSITION);
        if (!has_slew || !(load.r * load.c_far > 0))
            return out;
        // The smaller the capacitance, the faster the output, and the less
        // of c_far it charges: from the total, each pass comes down. Secant
        // steps, because substituting the charge back barely moves when the
        // wire's resistance is near the driver's.
        auto solve = [&](double fraction, double &ceff, int &iterations)
        {
            ArcDelay at = *at_total;
            double last_ceff = 0, last_error = 0;
            while (iterations < max_ceff_iterations)
            {
                const double error = effective_capacitance(load, fraction * at.slew) - ceff;
                double step = error;
                if (iterations++ > 0)
                    if (const double slope = (error - last_error) / (ceff - last_ceff); slope < 0)
                        step = -error / slope;
                const double next = std::clamp(ceff + step, load.c_near, total);
                const bool settled = std::abs(next - ceff) <= ceff_tolerance * next;
                last_ceff = ceff;
                last_error = error;
                ceff = next;
                at = *arc_delay(arc, th, in_rf, out_rf, in_slew, ceff);
                if (settled)
                    return at;
            }
            out.converged = false;
            return at;
        };
        const ArcDelay delay = solve(progress(th.output[out_rf], out_rf), out.ceff_delay, out.iterations_delay);
        const ArcDelay slew = solve(slew_end(th, out_rf), out.ceff_slew, out.iterations_slew);
        out.delay = delay.delay;
        out.slew = slew.slew;
        out.beyond = std::max(delay.beyond, slew.beyond);
        return out;
    }

    double driver_resistance(const liberty::CompiledArc &arc, const Thresholds &th, int in_rf, int out_rf, double in_slew, double load)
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
