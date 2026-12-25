#pragma once
// What the simulators print for a deck's .meas statements (plan §5.16.1).

#include "util/error.hpp"

#include <le/extension.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sta::spice
{
    struct Measurement
    {
        /// @brief In lower case: simulators change it in their own ways.
        std::string name;
        /// @brief SI; empty when the simulator couldn't measure it.
        std::optional<double> value;
        bool operator==(const Measurement &) const = default;
    };
    /// @brief One analysis's, in the file's order.
    using Measurements = std::vector<Measurement>;

    /// @brief Where a simulator writes them: `log` for ngspice, else a file beside the
    /// deck named after it.
    std::string results_file(le::StaSpiceSimulator simulator, const std::string &deck, const std::string &log);

    /// @brief Reads them: one entry for each analysis in the file (each point of a
    /// sweep). STA-SPC-007 when the text has none or isn't what the simulator writes.
    Result<std::vector<Measurements>> parse_results(le::StaSpiceSimulator simulator, std::string_view text);
    /// @brief The same for a file.
    Result<std::vector<Measurements>> read_results(le::StaSpiceSimulator simulator, const std::string &file);
}
