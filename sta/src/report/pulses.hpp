#pragma once
// sta_clock_pulses (plan §5.13.3), as text.

#include "engine/engine.hpp"
#include "report/common.hpp"
#include "search/pulses.hpp"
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
    inline constexpr std::uint8_t all_pulses = (1U << search::pulse_kinds) - 1;
    /// @brief Those checks, for `kinds` (search::pulse_bit()s).
    Result<CheckLists> list_pulses(Engine &engine, const le::ext::ReadView &view, const CheckOptions &options, std::uint8_t kinds);
}
