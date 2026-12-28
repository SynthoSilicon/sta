#pragma once
// The highest glitch several neighbours make together on a net that is held at a
// rail (plan §5.10.4, STA-123). Plain values in and out: no database, no graph.

#include "si/delta.hpp"

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace sta::si
{
    /// @brief A glitch's course: times, and volts from the net's level towards the
    /// other one, straight between them and 0 outside. Its peak is at time 0.
    using GlitchWave = std::vector<std::pair<double, double>>;

    struct GlitchShape
    {
        /// @brief The highest voltage and when it is, and how long the glitch is above half of it.
        double height = 0;
        double width = 0;
        double peak_time = 0;
    };
    /// @brief The shape of samples in order of time. All 0 when nothing is above 0.
    GlitchShape glitch_shape(const GlitchWave &samples);
    double volts_at(const GlitchWave &wave, double time);
    /// @brief The same within `volts` of it everywhere, with fewer samples.
    GlitchWave thinned(const GlitchWave &wave, double volts);
    /// @brief A triangle of this height, and width at half of it.
    GlitchWave triangle(double height, double width);
    /// @brief Two glitches at once with their peaks together.
    GlitchWave sum(const GlitchWave &a, const GlitchWave &b);
    /// @brief At each time the higher of the two, or a little more: never less.
    GlitchWave envelope(const GlitchWave &a, const GlitchWave &b);

    /// @brief One time a glitch may be highest: `pivot`, an aggressor, starts as
    /// early or as late as it may after some clock edge, and the others may start
    /// in `windows`, after it does.
    struct GlitchPlacement
    {
        std::size_t pivot = 0;
        std::vector<std::vector<SwitchingWindow>> windows; // per aggressor; the pivot's isn't read
    };

    /// @brief A neighbour's noise, and how many volts it swings.
    struct GlitchSource
    {
        const Pulse *pulse = nullptr;
        double swing = 0;
    };

    struct CombinedGlitch
    {
        /// @brief The highest voltage, and how long the glitch is above half of it.
        double height = 0;
        double width = 0;
        /// @brief Per source: what it adds where the glitch is highest.
        std::vector<double> parts;
        /// @brief Per source: when its ramp starts for that, after any one time; NaN for one
        /// that is left out.
        std::vector<double> starts;
        /// @brief Its course, from any one time on.
        GlitchWave wave;
    };

    /// @brief The highest glitch over `placements`; with none, the sources may
    /// switch at any time and every peak comes at once. `apart[i * n + j]`:
    /// sources i and j are never both there (physically exclusive clocks).
    ///
    /// The windows of two sources that aren't the pivot are each kept, but not
    /// checked against each other, so with clocks of three or more periods it may be too high.
    CombinedGlitch worst_glitch(std::span<const GlitchSource> sources, std::span<const GlitchPlacement> placements, std::span<const std::uint8_t> apart = {});
}
