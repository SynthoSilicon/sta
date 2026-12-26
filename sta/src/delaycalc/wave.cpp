#include "delaycalc/wave.hpp"

#include <algorithm>

namespace sta::delaycalc
{
    double time_at(const WaveTimes &times, double fraction)
    {
        const auto above = std::ranges::upper_bound(wave_fractions, fraction);
        const std::size_t high = std::clamp<std::size_t>(static_cast<std::size_t>(above - wave_fractions.begin()), 1, wave_points - 1), low = high - 1;
        if (fraction == wave_fractions[low])
            return times[low];
        return times[low] + (times[high] - times[low]) * ((fraction - wave_fractions[low]) / (wave_fractions[high] - wave_fractions[low]));
    }

    double pole_across(const WaveTimes &times, double from, double to, double volts, double tau)
    {
        double at = from, time = time_at(times, from);
        for (std::size_t k = 0; k < wave_points && at < to; ++k)
        {
            if (wave_fractions[k] <= at)
                continue;
            const double next = std::min(wave_fractions[k], to), then = next == to ? time_at(times, to) : times[k];
            volts = pole_after(volts, at, next, then - time, tau);
            at = next;
            time = then;
        }
        return volts;
    }
}
