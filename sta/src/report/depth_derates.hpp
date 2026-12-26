#pragma once
// sta_depth_derates (plan §5.9.2), as text.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_depth_derates' arguments: each cell's depth and
    /// distance as part of a clock's way and of data, and its derates. Brings timing up to date first.
    /// -file and -append are the caller's; `date` goes into the first lines.
    Result<std::string> depth_derates(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
