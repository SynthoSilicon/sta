#pragma once
// Solves (G + D)·x = b for an RC network's conductances G and a conductance
// to ground D at each node, many times over with other D and b: what each
// step of a transient needs.

#include "parasitics/topology.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace sta::parasitics
{
    /// @brief The order a network's nodes are eliminated in, fewest
    /// neighbours first, and the resistors between the rest each one leaves:
    /// none in a tree, so everything is O(N) there. Immutable: threads share
    /// it, each with a Factor of its own.
    class Elimination
    {
    public:
        explicit Elimination(const Topology &topology);

        /// @brief The matrix for one D, as each eliminated node's resistors
        /// replaced by ones between its neighbours (star to mesh). It only ever adds
        /// positive conductances, so nothing is lost to cancellation however
        /// far apart they are.
        class Factor
        {
        public:
            /// @brief `elimination` must outlive it.
            explicit Factor(const Elimination &elimination);
            /// @brief Sets D (siemens, non-negative; at least one positive;
            /// infinite holds a node at 0 V).
            void set(std::span<const double> ground);
            /// @brief Solves in place: `x` is b, then x.
            void solve(std::span<double> x) const;

        private:
            const Elimination &e_;
            std::vector<double> ground_; // per node, what is eliminated before it included
            std::vector<double> link_;   // per link: siemens while eliminating
            std::vector<double> share_;  // per link: its part of its node's total
            std::vector<double> total_inverse_; // per node
        };

    private:
        // The nodes in order; node order_[i]'s links to later ones are
        // [first_[i], first_[i + 1]), each to node to_[link].
        std::vector<std::uint32_t> order_;
        std::vector<std::uint32_t> first_;
        std::vector<std::uint32_t> to_;
        // Per link: the network's own conductance (0 for one elimination makes).
        std::vector<double> own_;
        // For each node, each pair of its links in turn: the link between
        // the two nodes they go to.
        std::vector<std::uint32_t> between_;
    };
}
