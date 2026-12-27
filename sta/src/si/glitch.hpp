#pragma once
// The highest glitch several neighbours make together on a net that is held at a
// rail (plan §5.10.4, STA-123). Plain values in and out: no database, no graph.

#include "si/delta.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace sta::si
{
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
    };

    /// @brief The highest glitch over `placements`; with none, the sources may
    /// switch at any time and every peak comes at once. `apart[i * n + j]`:
    /// sources i and j are never both there (physically exclusive clocks).
    ///
    /// The windows of two sources that aren't the pivot are each kept, but not
    /// checked against each other, so with clocks of three or more periods it may be too high.
    CombinedGlitch worst_glitch(std::span<const GlitchSource> sources, std::span<const GlitchPlacement> placements, std::span<const std::uint8_t> apart = {});
}
