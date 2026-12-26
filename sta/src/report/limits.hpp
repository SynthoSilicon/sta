#pragma once
// sta_limits (plan §5.13.3), as text.

#include "engine/engine.hpp"
#include "report/common.hpp"
#include "search/limits.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_limits' arguments: each pin's or driver's
    /// transition, load and fanout against its tightest limit. Brings timing up to date first. -file and
    /// -append are the caller's; `date` goes into the first lines.
    Result<std::string> limits(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
    inline constexpr std::uint8_t all_limits = (1U << search::limit_kinds) - 1;
    /// @brief Those checks of one scenario, from its timing. An error when its corner's libraries can't be told.
    Result<search::LimitChecks> scenario_limits(Engine &engine, const le::Root &root, const le::StaScenarioData &scenario, const search::Slacks &slacks, std::uint8_t kinds, bool passing);
    /// @brief Those checks, for `kinds` (search::limit_bit()s).
    Result<CheckLists> list_limits(Engine &engine, const le::ext::ReadView &view, const CheckOptions &options, std::uint8_t kinds);
}
