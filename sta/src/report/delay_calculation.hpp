#pragma once
// sta_report_delay_calculation (plan §5.7.3): how the delays from one pin to
// another were worked out, step by step.

#include "delaycalc/delay_calc.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <string>

namespace sta::report
{
    struct DelayCalculationOptions
    {
        /// @brief delaycalc::early or late.
        int min_max = delaycalc::late;
        le::UserUnits units;
        /// @brief Digits after the decimal point.
        int digits = 6;
    };

    /// @brief The report for every arc from flat pin `from` to flat pin `to`:
    /// a cell's arcs, or a net's from its driver to a load. Its numbers are
    /// `delays`' own, worked out again. STA-DLY-008 when no arc joins them.
    Result<std::string> delay_calculation(const delaycalc::DelayCalc &delays, netlist::Index from, netlist::Index to,
                                          const DelayCalculationOptions &options);
}
