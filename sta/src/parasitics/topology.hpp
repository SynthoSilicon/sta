#pragma once
// A net's RC network as its solvers see it: its nodes and resistors once the
// 0-ohm resistors are shorted and what the driver doesn't reach is left out.

#include "parasitics/network.hpp"
#include "util/error.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace sta::parasitics
{
    /// @brief A resistor between two distinct nodes of a Topology.
    struct Edge
    {
        std::uint32_t a, b;
        double ohms;
    };

    /// @brief A network's distinct nodes: those joined by 0-ohm resistors are
    /// one, and those without a resistive path to the driver have none.
    struct Topology
    {
        static constexpr std::uint32_t none = UINT32_MAX;

        /// @brief Distinct nodes, all connected to the driver.
        std::uint32_t count = 0;
        /// @brief The driver's distinct node.
        std::uint32_t driver = 0;
        /// @brief Per node of the network: its distinct node, or `none`.
        std::vector<std::uint32_t> node;
        std::vector<Edge> edges;
        /// @brief How many nodes of the network have none.
        std::size_t disconnected = 0;
        /// @brief Whether the distinct nodes form a tree.
        bool tree = true;

        /// @brief Checks and reads a network. One with no resistors is lumped:
        /// every node is the driver's. Errors (STA-PAR-001): an index out of
        /// range, arrays of different lengths, a negative or non-finite value.
        static Result<Topology> of(std::uint32_t node_count, const Resistors &resistors, std::uint32_t driver);
        /// @brief The sum, per distinct node, of a value per node.
        std::vector<double> lump(std::span<const double> values) const;
    };

    /// @brief STA-PAR-001 unless `caps` has one non-negative, finite value per node.
    Result<void> check_caps(std::uint32_t node_count, std::span<const double> caps);
}
