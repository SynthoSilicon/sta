#pragma once
// Text about voltage models (plan §5.11.6): what an analysis found at each voltage, and the
// models there are.

#include "delaycalc/voltage_scaling.hpp"
#include "util/units.hpp"

#include <le/extension.hpp>

#include <liberty/compiled.hpp>

#include <string>

namespace sta::report
{
    /// @brief The errors at each voltage by both methods, and the method and margins that
    /// `model` has. Times are in `units`.
    std::string voltage_errors(const delaycalc::VoltageLibraries &libraries, const delaycalc::Measured &measured, const le::StaVoltageModelData &model, const util::UserUnits &units,
                               int digits);

    /// @brief One model, and whether its libraries are loaded as it needs them.
    std::string voltage_model(const std::string &token, const le::StaVoltageModelData &model, const liberty::CompiledLibraries &libraries, const util::UserUnits &units, int digits);
}
