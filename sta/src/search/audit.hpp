#pragma once
// What is missing from a scenario's constraints, or stands in the way of timing
// all of it (plan §5.8.9, STA-068): registers without a clock, ports without a
// delay, endpoints nothing is checked at, and so on.

#include "delaycalc/delay_calc.hpp"
#include "graph/timing_graph.hpp"
#include "search/clock_network.hpp"
#include "search/slacks.hpp"
#include "upf/voltage_checks.hpp"

#include <le/extension.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace sta::search
{
    enum class AuditKind : std::uint8_t
    {
        clock_missing,
        several_clocks,
        clock_ideal,
        clocks_unexpanded,
        generated_clock_broken,
        input_without_delay,
        output_without_delay,
        delay_incomplete,
        endpoint_unchecked,
        latches_in_series,
        loop,
        black_box,
        net_without_rc,
        cell_without_currents,
        cell_without_variation,
        level_shifter_missing,
        level_shifter_wrong,
        isolation_missing,
        always_on_switched,
        supply_mismatch,
        other_voltage,
    };
    struct AuditInfo
    {
        const char *name;
        const char *finds;
    };
    /// @brief By AuditKind.
    inline constexpr std::array<AuditInfo, 21> audit_kinds{{
        {"clock_missing", "clock pins of registers and latches that no clock gets to"},
        {"several_clocks", "such pins with clocks that set_clock_groups doesn't keep apart"},
        {"clock_ideal", "clocks whose network has no computed delay"},
        {"clocks_unexpanded", "clocks with paths between them and no common period"},
        {"generated_clock_broken", "generated clocks without edges, or that their master doesn't get to"},
        {"input_without_delay", "inputs without set_input_delay"},
        {"output_without_delay", "outputs without set_output_delay"},
        {"delay_incomplete", "input and output delays without a clock, or not set for every case"},
        {"endpoint_unchecked", "data pins and outputs where no path is checked"},
        {"latches_in_series", "latches that get data from another that is open at the same time"},
        {"loop", "combinational loops, which are cut at one place"},
        {"black_box", "cells without timing"},
        {"net_without_rc", "nets without parasitics"},
        {"cell_without_currents", "cells timed by their delay tables where others have output currents"},
        {"cell_without_variation", "cells whose delays or checks count as exact in statistical timing"},
        {"level_shifter_missing", "pins at another voltage than their driver, without a level shifter"},
        {"level_shifter_wrong", "level shifters for another direction or other voltages"},
        {"isolation_missing", "pins that are on while their driver is off, without isolation"},
        {"always_on_switched", "always-on cells whose supply comes from a power switch"},
        {"supply_mismatch", "power pins on another supply in the netlist than in the power intent"},
        {"other_voltage", "cells timed with a library for another voltage, by a voltage exception"},
    }};

    /// @brief One thing found.
    struct Finding
    {
        enum class Object : std::uint8_t
        {
            pin, ///< or port
            net,
            cell,
            clock, ///< in `clock`, as modes have clocks of their own
        };
        AuditKind kind{};
        Object object{};
        netlist::Index index = netlist::none;
        std::string clock;
        std::string why;

        friend auto operator<=>(const Finding &, const Finding &) = default;
    };

    struct AuditInputs
    {
        const ClockNetwork &network;
        /// @brief Null when the scenario's delays, or its slacks, can't be worked
        /// out: what needs them isn't looked for (audit_possible()).
        const delaycalc::DelayCalc *delays = nullptr;
        const Slacks *slacks = nullptr;
        /// @brief The corner's early and late bindings.
        std::shared_ptr<const graph::CornerBinding> binding[2];
        /// @brief Whether they are the scenario's, with each cell from the library of its voltages.
        bool at_voltages = true;
        /// @brief Which supply each pin has (null: what needs it isn't looked for), the supplies'
        /// voltages in the scenario, the mode's rule for level shifters, and all power states of the design.
        std::shared_ptr<const power::Supplies> supplies;
        std::vector<power::SupplyVoltage> volts;
        power::ShiftRule shift;
        std::span<const std::shared_ptr<const power::PowerState>> states;
        /// @brief The scenario's analyses.
        bool setup = true;
        bool hold = true;
        /// @brief clock_lcm_limit.
        int edge_limit = 1000;
    };

    /// @brief Whether a kind can be looked for with these inputs.
    bool audit_possible(AuditKind kind, const AuditInputs &in);
    /// @brief What there is of one kind, in the netlist's or the clocks' order.
    /// `root` is read while it runs.
    std::vector<Finding> audit(AuditKind kind, const le::Root &root, const AuditInputs &in);
}
