#pragma once
// The commands around voltage models (plan §5.11.6). Each takes its own views.

#include "delaycalc/voltage_scaling.hpp"
#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>
#include <vector>

namespace sta::results
{
    /// @brief A Liberty library by its token or name, or null.
    const le::liberty::CompiledLibrary *named_library(const le::ext::ReadView &view, const le::liberty::CompiledLibraries &libraries, const std::string &word);

    /// @brief The model that these errors make. STA-UPF-024 when they are too large for one,
    /// or there is no delay or transition time among them. `low` to `high` is its range.
    Result<le::StaVoltageModelData> make_voltage_model(const delaycalc::VoltageLibraries &libraries, const delaycalc::Measured &measured, double low, double high,
                                                       le::StaVoltageModelSource source, const std::string &run_directory, const std::string &made_by);

    struct AnalysedVoltages
    {
        std::string token; ///< the model's
        std::string text;  ///< what was found
    };
    /// @brief sta_analyze_voltage_scaling: leaves out each inner library in turn, and stores the
    /// model. Warns of tables that not every library has (STA-UPF-025).
    Result<AnalysedVoltages> analyze_voltage_scaling(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);

    /// @brief sta_set_voltage_model: gives the model's token.
    Result<std::string> set_voltage_model(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);
    /// @brief sta_write_voltage_models: gives the file's name. STA-RPT-005 when it can't be
    /// written, STA-UPF-026 when there is no model to write.
    Result<std::string> write_voltage_models(le::ext::ExtensionContext &ctx, std::span<const std::string> args, const std::string &date);
    /// @brief sta_show_voltage_models's text.
    Result<std::string> show_voltage_models(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);
}
