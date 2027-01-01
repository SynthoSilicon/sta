#pragma once
// What a design with several supplies lacks, or has wrong (plan §5.11.5): level
// shifters, isolation, always-on cells whose supply can be switched off, and power pins
// that the netlist and the power intent put on different supplies.

#include "graph/timing_graph.hpp"
#include "upf/supplies.hpp"
#include "upf/voltages.hpp"

#include <le/extension.hpp>

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace sta::power
{
    /// @brief One thing found, at a pin or a leaf.
    struct SupplyProblem
    {
        Index index = none;
        std::string why;
    };

    /// @brief Which voltage differences need a level shifter: those above both thresholds.
    struct ShiftRule
    {
        le::StaLevelShifterRuleKind kind = le::StaLevelShifterRuleKind::ALL;
        double volts = 0;
        /// @brief Of the driver's voltage.
        double percent = 0;

        /// @brief A mode's (set_level_shifter_strategy, set_level_shifter_threshold).
        static ShiftRule of(const le::Root &root, le::StaModeId mode);
        /// @brief Differences of up to a millivolt never do.
        bool needs(double from, double to) const;
    };

    /// @brief Pins with other voltages than their driver has, early or late, and no level shifter.
    std::vector<SupplyProblem> missing_level_shifters(const graph::TimingGraph &graph, const Supplies &supplies, std::span<const SupplyVoltage> volts, const ShiftRule &rule);
    /// @brief Level shifters for the other direction, outside their library's voltage ranges, or
    /// whose input isn't at its driver's voltage. `cells`: what the corner times each leaf with.
    std::vector<SupplyProblem> wrong_level_shifters(const le::Root &root, const graph::TimingGraph &graph, const Supplies &supplies, std::span<const SupplyVoltage> volts,
                                                    std::span<const le::liberty::CompiledCell *const> cells);
    /// @brief Pins that are on in a power state where what drives them is off, without an isolation
    /// cell. States that say both supplies' status count; where none does, those that say the driver's is off.
    std::vector<SupplyProblem> missing_isolation(const graph::TimingGraph &graph, const Supplies &supplies, std::span<const std::shared_ptr<const PowerState>> states);
    /// @brief Always-on cells, and cells with a backup supply, that have it from a power switch.
    /// Not isolation cells: missing_isolation() says where theirs is off too early.
    std::vector<SupplyProblem> switched_always_on(const Supplies &supplies);
    /// @brief Cells with a power pin that the netlist has on another supply than the power intent, once
    /// for each such pin (Supplies::disagreements()).
    std::vector<SupplyProblem> mismatched_supplies(const Supplies &supplies);
}
