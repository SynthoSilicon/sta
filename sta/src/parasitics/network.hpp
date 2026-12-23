#pragma once
// RC network reduction (plan §5.6.2): the moments of a net's RC network seen
// from its driver, and the driving-point pi model fitted to them. Pure
// numerics over plain arrays, so delay calculation, tests and tools share it.

#include "util/error.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace sta::parasitics
{
    /// @brief A network's resistors, as parallel arrays (`a[i]`, `b[i]`,
    /// `ohms[i]`), in ohms.
    struct Resistors
    {
        std::span<const std::uint32_t> a;
        std::span<const std::uint32_t> b;
        std::span<const double> ohms;
        /// @brief Multiplies every resistance (an RC corner's resistance_scale).
        double scale = 1.0;
    };

    struct MomentOptions
    {
        /// @brief Networks with loops of up to this many nodes are solved by
        /// dense Cholesky; larger ones by preconditioned conjugate gradient.
        std::size_t dense_limit = 64;
        /// @brief Solve as a mesh even when the network is a tree (tests).
        bool force_mesh = false;
        /// @brief Conjugate gradient stops when the residual is below this
        /// fraction of the right-hand side.
        double tolerance = 1e-12;
    };

    /// @brief The first three voltage moments at every node, for a unit
    /// step at the driver: `V_k(s) = 1 - m1[k]·s + m2[k]·s² - m3[k]·s³ + …`.
    /// m1 is the Elmore delay (seconds), m2 in seconds², m3 in seconds³.
    /// Nodes with no resistive path to the driver get 0 and are counted in
    /// `disconnected`.
    struct Moments
    {
        std::vector<double> m1;
        std::vector<double> m2;
        std::vector<double> m3;
        /// @brief Whether the network (after shorting 0-ohm resistors) was a tree.
        bool tree = true;
        std::size_t disconnected = 0;
        /// @brief Per node: whether it has a resistive path to the driver.
        std::vector<bool> connected;
    };

    /// @brief The moments of the network driven at `driver`, with ground
    /// capacitance `caps[k]` (farads) at node k. Resistors of 0 ohms short
    /// their nodes. A network with no resistors is lumped: every node is at
    /// the driver. Errors: a node index out of range or a negative or
    /// non-finite value (STA-PAR-001); conjugate gradient not converging
    /// (STA-PAR-002).
    Result<Moments> moments(std::uint32_t node_count, const Resistors &resistors, std::span<const double> caps, std::uint32_t driver,
                            const MomentOptions &options = {});

    /// @brief The driving-point admittance `Y(s) = y1·s + y2·s² + y3·s³ + …`
    /// of a network from its moments: y1 = ΣC, y2 = -ΣC·m1, y3 = ΣC·m2,
    /// over the nodes connected to the driver.
    struct Admittance
    {
        double y1 = 0, y2 = 0, y3 = 0;
    };
    Admittance admittance(const Moments &moments, std::span<const double> caps);

    /// @brief A driving-point pi model: `c_near` at the driver, `r` to
    /// `c_far`.
    struct PiModel
    {
        double c_near = 0;
        double r = 0;
        double c_far = 0;

        double total() const { return c_near + c_far; }
        bool operator==(const PiModel &) const = default;
    };

    /// @brief The pi model with the same first three admittance moments
    /// (O'Brien and Savarino, ICCAD 1989): c_far = y2²/y3, r = -y3²/y2³,
    /// c_near = y1 - c_far. A network with no resistance gives a single
    /// capacitance (r = c_far = 0).
    PiModel pi_model(const Admittance &y);
}
