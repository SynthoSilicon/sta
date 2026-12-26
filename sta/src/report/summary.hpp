#pragma once
// sta_summary (plan §5.13.3), as text.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_summary's arguments: slacks by scenario and
    /// path group, and how many pins fail the other checks. Brings timing up to date first.
    /// -file and -append are the caller's; `date` goes into the first lines.
    Result<std::string> summary(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
