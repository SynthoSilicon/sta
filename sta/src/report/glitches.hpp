#pragma once
// sta_glitches (plan §5.10.4), as text.

#include "engine/engine.hpp"
#include "report/common.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_glitches' arguments: each receiver's worst glitch
    /// against what it bears. Brings timing up to date first. Empty, with a warning, when no net
    /// has a coupling capacitance to another. -file and -append are
    /// the caller's; `date` goes into the first lines.
    Result<std::string> glitches(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
    inline constexpr unsigned all_glitches = 0xf;
    /// @brief Those of the scenarios that glitches are worked out in without being asked:
    /// with the option glitches, else where `noise` is on.
    std::vector<le::StaScenarioId> glitch_scenarios(const le::Root &root, std::span<const le::StaScenarioId> scenarios);
    struct GlitchLists : CheckLists
    {
        /// @brief How many nets have couplings, as a line.
        std::string coupled;
    };
    /// @brief Those glitches, for `regions` (a bit per si::NoiseRegion). `endpoints`: only at
    /// registers; `neighbours`: also what is behind each one listed. A scenario
    /// without couplings is `off`, with a warning.
    Result<GlitchLists> list_glitches(Engine &engine, const le::ext::ReadView &view, const CheckOptions &options, unsigned regions, bool endpoints = false, bool neighbours = false);

    /// @brief STA-SI-003: a scenario's nets have no couplings to get a glitch from.
    void warn_uncoupled(Engine &engine, const std::string &scenario, const si::CoupledNets &nets);
}
