#pragma once
// sta_clock_pulses (plan §5.13.3), as text.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_clock_pulses' arguments: how long the clocks stay
    /// high and low at each pin, and their periods, against its longest minimum.
    /// Brings timing up to date first. -file and -append are the caller's; `date`
    /// goes into the first lines.
    Result<std::string> pulses(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
