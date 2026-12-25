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

        /// @brief Per node of the topology, its place in the order: what a
        /// Factor's values are indexed by.
        const std::vector<std::uint32_t> &places() const { return places_; }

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
            /// infinite holds a node at 0 V), by the nodes' places.
            void set(std::span<const double> ground);
            /// @brief Solves in place: `x` is b, then x, by the nodes' places.
            void solve(std::span<double> x) const
            {
                solve(x, [](std::size_t, double) {});
            }
            /// @brief Calls `solved(place, value)` with each value of x as it is known, the last place first.
            template <typename Solved>
            void solve(std::span<double> x, Solved solved) const;

        private:
            const Elimination &e_;
            std::vector<double> ground_; // per node, what is eliminated before it included
            std::vector<double> link_;   // per link: siemens while eliminating
            std::vector<double> share_;  // per link: its part of its node's total
            std::vector<double> total_inverse_; // per node
        };

    private:
        std::vector<std::uint32_t> places_;
        // By place: the links of the node there to later ones are
        // [first_[i], first_[i + 1]), each to the node at place to_[link]. In a
        // tree every node but the last has one: `tree_`, and link i is node i's.
        bool tree_ = false;
        std::vector<std::uint32_t> first_;
        std::vector<std::uint32_t> to_;
        // Per link: the network's own conductance (0 for one elimination makes).
        std::vector<double> own_;
        // For each node, each pair of its links in turn: the link between
        // the two nodes they go to.
        std::vector<std::uint32_t> between_;
    };

    template <typename Solved>
    void Elimination::Factor::solve(std::span<double> values, Solved solved) const
    {
        const std::size_t n = ground_.size();
        double *const x = values.data();
        const double *const share = share_.data(), *const inverse = total_inverse_.data();
        const std::uint32_t *const to = e_.to_.data(), *const first = e_.first_.data();
        if (e_.tree_)
        {
            for (std::size_t i = 0; i + 1 < n; ++i)
                x[to[i]] += share[i] * x[i];
            solved(n - 1, x[n - 1] *= inverse[n - 1]);
            for (std::size_t i = n - 1; i-- > 0;)
                solved(i, x[i] = x[i] * inverse[i] + share[i] * x[to[i]]);
            return;
        }
        for (std::size_t i = 0; i < n; ++i)
            for (std::uint32_t l = first[i]; l < first[i + 1]; ++l)
                x[to[l]] += share[l] * x[i];
        for (std::size_t i = n; i-- > 0;)
        {
            double v = x[i] * inverse[i];
            for (std::uint32_t l = first[i]; l < first[i + 1]; ++l)
                v += share[l] * x[to[l]];
            solved(i, x[i] = v);
        }
    }
}
