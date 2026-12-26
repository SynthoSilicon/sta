#pragma once
// What the reports on clocks, constraints and nets are asked for: the options they
// all take, and their first lines.

#include "engine/engine.hpp"
#include "report/common.hpp"
#include "report/path_selection.hpp"

#include <le/extension.hpp>

#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sta::report
{
    struct Request
    {
        sdc::ParsedArgs args;
        int digits = 3;
        std::vector<le::StaScenarioId> scenarios;
        std::vector<std::string> names; ///< theirs
        util::UserUnits units;
        std::shared_ptr<const netlist::FlatNetlist> netlist;
        /// @brief -clocks; empty without it.
        std::optional<Named> clocks;

        /// @brief A value in the report's units, "-" for NaN.
        std::string value(double x, util::Quantity quantity) const;
        std::string time(double x) const { return value(x, util::Quantity::time); }
        /// @brief Whether -clocks names a clock of `mode`, or isn't given.
        bool wants(const std::string &clock, le::StaModeId mode) const;
        /// @brief The scenarios' modes, each once.
        std::vector<le::StaModeId> modes(const le::Root &root) const;
        /// @brief The first scenario of a mode.
        le::StaScenarioId scenario_of(const le::Root &root, le::StaModeId mode) const;
        /// @brief " in <what>" where there are several, for titles.
        static std::string in(const std::string &what, std::size_t several) { return several > 1 ? " in " + what : ""; }
        /// @brief The first lines, and an empty one. `units`: what the report has, "times in ns".
        std::string header(const std::string &command, std::span<const std::string> given, const std::string &date) const;
        std::string header(const std::string &command, std::span<const std::string> given, const std::string &date, const std::string &units) const;
    };

    /// @brief -scenarios, `more` and, for a report with values in it, -digits.
    sdc::ArgSpec request_spec(std::initializer_list<sdc::FlagSpec> more = {}, std::initializer_list<sdc::PositionalSpec> positionals = {}, bool digits = true);
    /// @brief Parses `args` and links the design.
    Result<Request> request(Engine &engine, const le::ext::ReadView &view, const sdc::ArgSpec &spec, const std::string &command, std::span<const std::string> args);

    /// @brief "a, b, c and 5 more".
    std::string few(const std::vector<std::string> &names);
}
