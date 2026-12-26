#pragma once
// The slack around one leaf if it had another cell: a delaycalc::WhatIf's
// delays taken through the arrivals there. Required times further on
// stay as they are, and so does everything about clocks.

#include "delaycalc/what_if.hpp"
#include "search/slacks.hpp"

#include <optional>

namespace sta::search
{
    /// @brief The worst slack of the paths that go through what is timed again,
    /// early and late, with the cell the leaf has and with the other. None without such paths.
    struct LocalSlack
    {
        std::optional<double> now[2];
        std::optional<double> then[2];
    };

    /// @brief Whether a leaf is in a clock's network: one of its outputs is a clock's.
    bool drives_clock(const ClockNetwork &network, netlist::Index instance);

    /// @brief `rc`: what the slacks' delays were made from, still as it was then. Changes
    /// nothing. The leaf must not be one that drives_clock().
    Result<LocalSlack> what_if(const le::Root &root, const Slacks &slacks, const parasitics::ParasiticCache &rc, delaycalc::OtherCell other);
}
