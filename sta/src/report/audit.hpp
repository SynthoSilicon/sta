#pragma once
// sta_audit (plan §5.13.3), as text.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_audit's arguments: what is missing from the constraints. It
    /// says what it could look at when timing itself fails. Brings timing up to date first. -file and
    /// -append are the caller's; `date` goes into the first lines.
    Result<std::string> audit(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
