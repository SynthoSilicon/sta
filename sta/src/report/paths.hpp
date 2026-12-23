#pragma once
// sta_paths (plan §5.13.2): the worst paths of the active scenarios, as text.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_paths' arguments (without its name;
    /// COMMANDS.md lists them), but -file and -append, which the caller
    /// handles. Brings timing up to date first; makes no object, so there has to be an active
    /// scenario. `date` goes into the first lines.
    Result<std::string> report_paths(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
