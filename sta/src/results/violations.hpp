#pragma once
// Everything that fails in a scenario as the objects of a snapshot
// (StaViolation): what sta_failures reports.

#include "engine/engine.hpp"
#include "report/path_names.hpp"
#include "results/stored_glitch.hpp"
#include "search/pulses.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace sta::results
{
    struct ViolationObjects
    {
        /// @brief Its snapshot, scenario, path, clock check and glitch aren't set yet.
        le::StaViolationData violation;
        /// @brief Which of the paths, clock checks and glitches given it is of, if any.
        std::optional<std::size_t> path, clock_check, glitch;
    };

    /// @brief A scenario's: each endpoint, pin or receiver that fails a kind of check once,
    /// by kind, then the least slack first, and of each kind at most `most`. `paths`
    /// and `clock_checks` are some of the scenario's, and `glitches` all its failing ones. The numbers are in
    /// the session's units.
    Result<std::vector<ViolationObjects>> violations(Engine &engine, const le::ext::ReadView &view, le::StaScenarioId scenario, const search::Slacks &slacks,
                                                     std::span<const search::TimingPath> paths, std::span<const search::PulseCheck *const> clock_checks,
                                                     std::span<const GlitchObjects> glitches, std::size_t most);
}
