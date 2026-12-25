#pragma once
// sta_glitches (plan §5.10.4), as text.

#include "engine/engine.hpp"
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

    /// @brief STA-SI-003: a scenario's nets have no couplings to get a glitch from.
    void warn_uncoupled(Engine &engine, const std::string &scenario, const si::CoupledNets &nets);
}
