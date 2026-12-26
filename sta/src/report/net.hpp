#pragma once
// sta_net (plan §5.13.3), as text: what drives a net, what it drives, and how its
// wire delays them.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_net's arguments. Brings delays up to date first. -file and
    /// -append are the caller's; `date` goes into the first lines.
    Result<std::string> net(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
