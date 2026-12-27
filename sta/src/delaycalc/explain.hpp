#pragma once
// One case of a cell arc worked out again, with what is behind its delay: for
// reports and stored delay calculations.

#include "delaycalc/ceff.hpp"
#include "delaycalc/delay_calc.hpp"

#include <optional>

namespace sta::delaycalc
{
    struct CellCase
    {
        /// @brief Canonical, at the arc's input.
        double in_slew = 0;
        /// @brief What the output drives.
        parasitics::PiModel load;
        LoadedArcDelay result;
        /// @brief Ohms; 0 without a transition table.
        double driver_ohms = 0;

        /// @brief Whether the load is timed as a pi model: else as one capacitance.
        bool resistive() const { return load.r > 0 && load.c_far > 0; }
    };
    /// @brief The case `delays` has at edge(e).delay[mm][in_rf][out_rf], which
    /// must exist, by the same functions. Overrides aren't in it. `in_slew`: with this one
    /// (canonical) at the input instead of the worst there.
    CellCase cell_case(const DelayCalc &delays, graph::EdgeId e, int mm, int in_rf, int out_rf, std::optional<double> in_slew = {});
}
