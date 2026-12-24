#pragma once
// sta_crosstalk_nets (plan §5.10.3): the nets crosstalk changes most, as text.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_crosstalk_nets' arguments (without its name;
    /// COMMANDS.md lists them), but -file and -append, which the caller
    /// handles. Brings timing up to date first; there has to be an active scenario.
    /// STA-RPT-006 when none of those reported has crosstalk. `date` goes into the first lines.
    Result<std::string> crosstalk_nets(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
