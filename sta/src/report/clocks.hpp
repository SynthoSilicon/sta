#pragma once
// The clocks as text (plan §5.13.3): sta_clocks, what they are and where they come
// from; sta_clock_skew, when they get to the registers; sta_shared_clock, what two
// registers' clocks have in common.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_clocks' arguments: each mode's clocks. Works no
    /// delays out. -file and -append are the caller's; `date` goes into the first lines.
    Result<std::string> clocks(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
    /// @brief The report for sta_clock_skew's arguments: for each scenario and clock edge,
    /// the first and the last of the pins it triggers something at.
    Result<std::string> clock_skew(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
    /// @brief The report for sta_shared_clock's arguments: the pins both clocks' ways
    /// go through, and what clock reconvergence pessimism removal gives back for them.
    Result<std::string> shared_clock(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
