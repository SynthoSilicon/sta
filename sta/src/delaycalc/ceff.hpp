#pragma once
// Effective capacitance (plan §5.7.3, STA-051): one cell arc driving an RC
// net, reduced to a pi model at the driver, as an NLDM table lookup at the
// single capacitance that takes the same charge. Plain values in and out:
// no database, no graph.

#include "delaycalc/nldm.hpp"
#include "delaycalc/wire.hpp"
#include "parasitics/network.hpp"

#include <algorithm>
#include <cmath>

namespace sta::graph
{
    struct NetCrossing;
}

namespace sta::delaycalc
{
    /// @brief The capacitance that takes the charge the pi model does while
    /// the driver ramps from 0 to `t`: `c_near` and the part of `c_far` its
    /// resistance hasn't shielded. The total for no resistance, `c_near` for t = 0.
    double effective_capacitance(const parasitics::PiModel &load, double t);

    /// @brief One arc's timing into an RC load.
    struct LoadedArcDelay : ArcDelay
    {
        /// @brief Whether it comes from the library's output currents (current_source.hpp), not from
        /// its delay tables. The first capacitance is then the one that gives the same delay, the
        /// second the charge taken from there to the end of the slew measurement over the voltage meanwhile.
        bool from_currents = false;
        /// @brief How much more capacitance than their pins' the receivers have (F), before and after the
        /// output passes its delay threshold.
        double receivers[2] = {};
        /// @brief The capacitances the delay and the slew were looked up at.
        double ceff_delay = 0;
        double ceff_slew = 0;
        /// @brief Passes each took (0: a lumped load needs none).
        int iterations_delay = 0;
        int iterations_slew = 0;
        /// @brief Whether both settled (to 0.1 %) within max_ceff_iterations.
        bool converged = true;
    };
    inline constexpr int max_ceff_iterations = 10;
    inline constexpr double ceff_tolerance = 1e-3;

    /// @brief The capacitance `ceff` that takes as much charge as the load: `needed(ceff)` is the
    /// one that would, for the output `ceff` gives. From the value it has, between `low` and `high`;
    /// false when it didn't settle within max_ceff_iterations, with the last value.
    template <typename Needed>
    bool settle(double &ceff, double low, double high, int &iterations, Needed needed)
    {
        // The smaller the capacitance, the faster the output, and the less of
        // the load behind the wire it charges. Secant steps, because
        // substituting the charge back barely moves when the wire's resistance
        // is near the driver's.
        double last_ceff = 0, last_error = 0;
        while (iterations < max_ceff_iterations)
        {
            const double error = needed(ceff) - ceff;
            double step = error;
            if (iterations++ > 0)
                if (const double slope = (error - last_error) / (ceff - last_ceff); slope < 0)
                    step = -error / slope;
            const double next = std::clamp(ceff + step, low, high);
            const bool settled = std::abs(next - ceff) <= ceff_tolerance * next;
            last_ceff = ceff;
            last_error = error;
            ceff = next;
            if (settled)
                return true;
        }
        return false;
    }

    /// @brief arc_delay() at the load's effective capacitances: the charge
    /// up to the output's delay threshold for the delay, and up to the end of
    /// its slew measurement for the slew. An arc with no transition table is
    /// looked up at the total capacitance.
    std::optional<LoadedArcDelay> arc_delay(const le::liberty::CompiledArc &arc, const Thresholds &thresholds, int in_rf, int out_rf,
                                            double in_slew, const parasitics::PiModel &load);

    /// @brief The resistance that, charging a capacitance near `load`,
    /// changes the output's transition with capacitance as the arc's table
    /// does (ohms): the driver's Thevenin resistance. 0 without a transition table.
    double driver_resistance(const le::liberty::CompiledArc &arc, const Thresholds &thresholds, int in_rf, int out_rf, double in_slew,
                             double load);

    /// @brief A threshold as the fraction of the transition done there: a
    /// falling output is at 1 - threshold.
    inline double progress(double threshold, int rf) { return rf == rise ? threshold : 1 - threshold; }
    /// @brief Where a transition's slew measurement starts and ends, as
    /// fractions of the transition done.
    inline double slew_start(const Thresholds &t, int rf) { return rf == rise ? t.lower[rf] : 1 - t.upper[rf]; }
    inline double slew_end(const Thresholds &t, int rf) { return rf == rise ? t.upper[rf] : 1 - t.lower[rf]; }
    /// @brief Where a load with these thresholds measures a wire's response.
    /// `crossing`: of a net between two voltages, or null.
    LoadFractions load_fractions(const Thresholds &t, int rf, const graph::NetCrossing *crossing = nullptr);
    /// @brief Whether a transition of the driver takes the load past its delay threshold: not one
    /// that ends before it, or starts after it.
    bool switches(const Thresholds &load, int rf, const graph::NetCrossing &crossing);
}
