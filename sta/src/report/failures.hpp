#pragma once
// sta_failures (plan §5.13.3), as text.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_failures' arguments: how many endpoints
    /// and pins fail each kind of check, and the worst of each. Brings timing up to date first.
    /// -file and -append are the caller's; `date` goes into the first lines.
    Result<std::string> failures(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
