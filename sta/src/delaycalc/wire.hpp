#pragma once
// Wire delay and slew (plan §5.7.4, STA-051): the voltage at a load of an RC
// network driven by a saturated ramp, from the load's moments, and when it
// crosses a threshold. Plain values in and out: no database, no graph.
//
// Voltages are fractions of the transition done, 0 to 1, for a rising and a
// falling one alike.

#include "delaycalc/wave.hpp"

#include <string_view>

namespace sta::delaycalc
{
    /// @brief A load's voltage moments (parasitics::Moments at its node).
    struct WireMoments
    {
        double m1 = 0;
        double m2 = 0;
        double m3 = 0;
    };

    /// @brief How a wire's transfer function was fitted to its moments.
    enum class WireFit : unsigned char
    {
        none,          ///< no delay: the load follows the driver
        one_pole,      ///< 1/(1 + m1·s)
        two_pole,      ///< 1/(1 + a1·s + a2·s²), from m1 and m2
        two_pole_zero, ///< (1 + b·s)/(1 + a1·s + a2·s²), from m1, m2 and m3
    };
    std::string_view wire_fit_name(WireFit fit);

    /// @brief A load's transfer function, as `Σ k[i]/(1 + tau[i]·s)` with
    /// `Σ k[i] = 1`: its step response never passes 1, and once above 0 only
    /// rises.
    struct WireModel
    {
        WireFit fit = WireFit::none;
        int poles = 0;
        double tau[2] = {};
        double k[2] = {};

        /// @brief The best fit the moments allow: two poles and a zero, then
        /// two poles, then one. A fit is refused when its poles aren't real
        /// and stable or its step response would overshoot.
        static WireModel of(const WireMoments &moments);
        /// @brief One pole at the Elmore delay (`wire_delay_model elmore`).
        static WireModel elmore(double m1);

        /// @brief The voltage at time `t`, for a driver ramp from 0 at time 0
        /// to 1 at time `ramp` (0: a step).
        double response(double t, double ramp) const;
        /// @brief When response() reaches `fraction` (0 to 1, both excluded).
        double crossing(double fraction, double ramp) const;
    };

    /// @brief A load's response to one driver ramp, for asking many times:
    /// what doesn't depend on the time is worked out once.
    class RampResponse
    {
    public:
        RampResponse(const WireModel &model, double ramp);

        /// @brief WireModel::response() and WireModel::crossing().
        double at(double t) const { return sample(t).volts; }
        double crossing(double fraction) const;

    private:
        struct Sample
        {
            double volts = 0, slope = 0, bend = 0; // the last two: its first and second derivatives
        };
        Sample sample(double t) const;

        WireModel model_;
        double ramp_;
        double lag_ = 0;                          // how far behind the ramp the load ends up while it lasts
        double rising_[2] = {}, settling_[2] = {}; // per pole: its weight during the ramp and after it
    };

    /// @brief The fractions of a transition a load is measured at: its delay
    /// threshold and its slew thresholds.
    struct LoadFractions
    {
        double delay = 0.5;
        double lower = 0.2;
        double upper = 0.8;
        /// @brief The load's swing over the driver's: its canonical slew is of a ramp over its own.
        double swing = 1;
    };

    struct WireTiming
    {
        /// @brief From the driver crossing its delay threshold to the load
        /// crossing its own (negative when the load's is much earlier in the
        /// transition).
        double delay = 0;
        /// @brief The load's slew, canonical: the time between its slew
        /// thresholds, extended to a full ramp.
        double slew = 0;
    };

    /// @brief A load's timing for a driver ramp of canonical slew `ramp`
    /// whose delay threshold is at `driver_fraction` of the transition.
    WireTiming wire_timing(const WireModel &model, double ramp, double driver_fraction, const LoadFractions &load);
    /// @brief The same for a driver with a waveform.
    WireTiming wire_timing(const WireModel &model, const Wave &driver, const LoadFractions &load);
}
