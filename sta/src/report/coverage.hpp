#pragma once
// sta_coverage (plan §5.13.3), as text.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief The report for sta_coverage's arguments: how many of the design's checks some scenario
    /// times, and for the others why none does, with the command that makes it so. Brings
    /// timing up to date first. -file and -append are the caller's; `date` goes into the first lines.
    Result<std::string> coverage(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
