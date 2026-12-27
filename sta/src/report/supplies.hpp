#pragma once
// sta_supplies (plan §5.11.2): the power domains, the supplies and what they feed.

#include "engine/engine.hpp"
#include "upf/supplies.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::report
{
    /// @brief Every domain with its primary supply, and every supply with its other names,
    /// the power switches that feed it and how many cells' power pins it feeds.
    std::string supplies(const le::Root &root, const power::Supplies &supplies);
    /// @brief The power pins of some leaves: each with its supply, and what said so.
    std::string cell_supplies(const power::Supplies &supplies, std::span<const netlist::Index> leaves);

    /// @brief The command's text. Links the design when it has to; STA-RPT-001 for a pattern that no cell matches.
    Result<std::string> supplies_command(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);

    /// @brief sta_voltages: each scenario's supplies, whether its power state has them on, and
    /// the voltage each has with what said so.
    Result<std::string> voltages(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date);
}
