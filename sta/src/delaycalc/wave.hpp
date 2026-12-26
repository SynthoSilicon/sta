#pragma once
// A cell output's transition as sampled voltages, for what a saturated ramp
// is too coarse for: the wire behind a current source driver. Plain values in
// and out: no database, no graph.

#include <array>
#include <cmath>

namespace sta::delaycalc
{
    /// @brief The fractions of a transition a waveform is sampled at. Every library's usual
    /// thresholds are among them, so these are exact.
    inline constexpr std::array<double, 14> wave_fractions{0, 0.02, 0.05, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 0.95, 1};
    inline constexpr std::size_t wave_points = wave_fractions.size();
    /// @brief When a voltage passes each of wave_fractions: it never goes back, and is
    /// straight between them.
    using WaveTimes = std::array<double, wave_points>;

    /// @brief When `times` pass a fraction from 0 to 1.
    double time_at(const WaveTimes &times, double fraction);

    /// @brief A driver's output waveform: seconds from when it passes the output
    /// delay threshold. Kept per driver, so in single precision.
    struct Wave
    {
        std::array<float, wave_points> at{};
        bool given = false;

        bool operator==(const Wave &) const = default;
        WaveTimes times() const
        {
            WaveTimes out;
            for (std::size_t k = 0; k < wave_points; ++k)
                out[k] = at[k];
            return out;
        }
    };

    /// @brief One RC pole's voltage, `time` seconds after `volts`, when what drives it goes
    /// straight from `from` to `to` meanwhile.
    inline double pole_after(double volts, double from, double to, double time, double tau)
    {
        if (!(time > 0))
            return volts;
        const double u = time / tau, settled = -std::expm1(-u);
        return to - (to - from) * settled / u + (volts - from) * (1 - settled);
    }

    /// @brief The voltage of a pole of `tau` that follows `times`, at `volts` when they pass the
    /// fraction `from`, once they pass `to`.
    double pole_across(const WaveTimes &times, double from, double to, double volts, double tau);
}
