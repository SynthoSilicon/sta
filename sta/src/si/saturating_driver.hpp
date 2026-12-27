#pragma once
// A net's driver while the net switches (plan §5.10.3): a transistor that gives its full
// current until the net is within half of the swing from its new level, where the
// current falls to 0 as the square law has it. So noise on a net that has far to
// go is there until the driver has replaced its charge, where a resistor would take it away at
// once. Plain values in and out: no database, no graph.
//
// Voltages are fractions of the net's swing.

#include <cmath>

namespace sta::si
{
    class SaturatingDriver
    {
    public:
        /// @brief How far from its rail the net is when the current starts to fall: a
        /// transistor's saturation voltage. Half of the swing fits ngspice's SKY130 best.
        static constexpr double knee = 0.5;

        /// @brief The driver that takes its net from `lower` to `upper` in the time that a
        /// ramp of canonical slew `slew` does.
        static SaturatingDriver of(double slew, double lower, double upper) { return SaturatingDriver((when(upper) - when(lower)) / ((upper - lower) * slew)); }

        /// @brief How fast its full current moves the net (1/s): infinite for a step.
        double rate() const { return rate_; }
        /// @brief How fast it moves the net when that is `left` from where the driver takes
        /// it; the other way when `left` is negative.
        double speed(double left) const { return rate_ * (left < 0 ? -part(-left) : part(left)); }
        /// @brief What part of the current of a resistance, that gives as much as the driver does near the
        /// rail, the driver gives `left` from there: less the farther, since it saturates.
        static double softened(double left) { return left > 0 ? part(left) * knee / (2 * left) : 1; }
        /// @brief How much less that resistance is than one which takes a net from `lower` to `upper`
        /// in the time the driver does.
        static double held(double lower, double upper) { return knee / 2 * std::log((1 - lower) / (1 - upper)) / (when(upper) - when(lower)); }

        /// @brief How far noise that would move the net at `noise` (1/s, less than rate())
        /// keeps it from where the driver takes it.
        double offset(double noise) const { return knee * (1 - std::sqrt(1 - noise / rate_)); }

    private:
        explicit SaturatingDriver(double rate) : rate_(rate) {}

        static double part(double left)
        {
            const double x = left / knee;
            return x >= 1 ? 1 : x * (2 - x);
        }
        // When the net gets to `level`, in units of 1/rate.
        static double when(double level)
        {
            const double x = (1 - level) / knee;
            return x >= 1 ? level : 1 - knee + knee / 2 * std::log((2 - x) / x);
        }

        double rate_;
    };
}
