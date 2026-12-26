#pragma once
// A stored path on the timing graph it came from, for what needs more of it than its
// numbers: the pins, the arcs and the check.

#include "delaycalc/delay_calc.hpp"
#include "search/mode_arcs.hpp"
#include "search/paths.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

namespace sta::results
{
    /// @brief `delays` and `arcs` are of the path's scenario, unchanged since it was
    /// stored. Of several arcs between two pins it is the one that made the path's time:
    /// the slowest for setup, the fastest for hold. STA-SPC-018 when a pin, an arc or the
    /// check isn't there.
    Result<search::TimingPath> live_path(const le::Root &root, le::StaPathId id, const delaycalc::DelayCalc &delays, const search::ModeArcs &arcs);
}
