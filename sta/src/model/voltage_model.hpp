#pragma once
// StaVoltageModel (plan §5.11.6): how well some libraries interpolate between their
// voltages. It is about the libraries' contents, so it is of use only while they are loaded
// as they were measured.

#include "liberty/compiled.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <optional>
#include <string>
#include <vector>

namespace sta::model
{
    /// @brief Why a model can't be: STA-UPF-023 for a value that is missing, out of range or
    /// doesn't go with the others.
    std::optional<Error> check_voltage_model(const le::StaVoltageModelData &data);

    /// @brief Whether its libraries are loaded as they were measured: STA-UPF-022 when one has
    /// other contents or, with `needs_all`, isn't loaded.
    Result<void> check_model_libraries(const le::StaVoltageModelData &data, const liberty::CompiledLibraries &libraries, bool needs_all = true);

    /// @brief Makes a model in place of those of the same libraries and supplies. Edits of `view`.
    Result<le::StaVoltageModelId> store_voltage_model(le::ext::WriteView &view, const le::StaVoltageModelData &data);

    /// @brief Every model, in the order they were made.
    std::vector<le::StaVoltageModelId> voltage_models(const le::Root &root);

    /// @brief The sta_set_voltage_model command that makes it, over several lines; in volts and
    /// seconds, with every digit.
    std::string voltage_model_command(const le::StaVoltageModelData &data);
    /// @brief The model that the command's words, without its name, make. STA-UPF-023, or the
    /// STA-SDC ids of options that aren't its own.
    Result<le::StaVoltageModelData> parse_voltage_model(const std::vector<std::string> &words);

    /// @brief The create check, and the update check that lets margins only be raised.
    void register_voltage_model_checks(le::ext::Registry &registry);
}
