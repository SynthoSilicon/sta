#pragma once
// Failing glitches as the objects of a snapshot (StaGlitch and its StaNeighbours).

#include "si/glitches.hpp"
#include "util/error.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <vector>

namespace sta::results
{
    struct GlitchObjects
    {
        /// @brief Its snapshot and scenario aren't set yet.
        le::StaGlitchData glitch;
        /// @brief Those that add most first. Their glitch isn't set yet.
        std::vector<le::StaNeighbourData> neighbours;
        /// @brief The receiver's flat pin.
        netlist::Index pin = netlist::none;
    };
    struct FailingGlitches
    {
        /// @brief Each receiver's worst glitch of each type that is higher than
        /// it bears and doesn't die out, the least slack first.
        std::vector<GlitchObjects> glitches;
        std::size_t receivers = 0; ///< with a glitch, failing or not
        std::size_t failing = 0;   ///< receivers with one of `glitches`
        std::size_t unheld = 0;    ///< nets that weren't checked
    };
    Result<FailingGlitches> failing_glitches(const si::Glitches &all, util::Executor &executor);
}
