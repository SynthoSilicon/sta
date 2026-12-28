#pragma once
// What the constraints do to the timing, as text (plan §5.13.3): sta_exceptions, which
// paths each timing exception is for; sta_constants, pins that don't switch;
// sta_cut_arcs, arcs that aren't timed; sta_units.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief "from a, b through n1 to c": the paths an exception names.
    std::string paths_of(const le::Root &root, le::StaExceptionId id);

    // -file and -append are the caller's; `date` goes into the first lines.

    /// @brief The report for sta_exceptions' arguments: each mode's exceptions, and at how many
    /// endpoints they match paths and win over others. Times each mode once more, with
    /// false paths left in.
    Result<std::string> exceptions(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
    /// @brief The report for sta_constants' arguments: each mode's constant pins and which
    /// others their value comes from.
    Result<std::string> constants(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
    /// @brief The report for sta_cut_arcs' arguments: the arcs each mode leaves out, by reason.
    Result<std::string> cut_arcs(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
    /// @brief The report for sta_units' arguments: what each mode's SDC and reports are in.
    Result<std::string> units(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
