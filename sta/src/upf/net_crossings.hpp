#pragma once
// The net connections between two voltages (plan §5.11.4), where the load's
// thresholds aren't at the same place in the driver's swing as in its own.

#include "graph/timing_graph.hpp"
#include "upf/voltage_exceptions.hpp"
#include "upf/voltages.hpp"

#include <span>
#include <vector>

namespace sta::power
{
    /// @brief Those of `graph`, by edge, with the supplies' voltages for early or late analysis. Voltages
    /// within a millivolt are the same. Grounds that aren't known are the same, at 0 V if both aren't;
    /// where a power supply isn't known there is no crossing, nor into a level shifter with one supply.
    /// Those at a cell that `exceptions` name are marked.
    std::vector<graph::NetCrossing> net_crossings(const graph::TimingGraph &graph, const Supplies &supplies, std::span<const SupplyVoltage> volts, bool late,
                                                  const VoltageExceptions &exceptions, util::Executor &executor);
}
