#pragma once
// The noise neighbouring nets couple onto a victim net (plan §5.10.2,
// STA-121): the victim's RC network, held or driven through a resistance at
// its driver, with each aggressor's coupling capacitances injecting the charge of
// a voltage ramp. The network is linear, so each aggressor is solved alone
// and noise adds up. Plain values in and out: no database, no graph.

#include "parasitics/elimination.hpp"
#include "parasitics/network.hpp"
#include "parasitics/topology.hpp"
#include "util/error.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace sta::si
{
    /// @brief A victim net's network. The spans are read only by
    /// VictimSolver::of().
    struct Victim
    {
        std::uint32_t node_count = 0;
        parasitics::Resistors resistors;
        /// @brief Capacitance to ground per node (farads): the wire's, the
        /// pins', and every coupling capacitance at its full value,
        /// whatever `coupling_cap_factor` is.
        std::span<const double> caps;
        std::uint32_t driver = 0;
        /// @brief The driver's resistance to its rail (0: an ideal driver).
        double driver_ohms = 0;
    };

    /// @brief One aggressor's coupling capacitance at a node of the victim.
    struct Injection
    {
        std::uint32_t node = 0;
        double farads = 0;
    };

    /// @brief The noise at one node, in volts per volt the aggressor
    /// swings, from the start of the aggressor's ramp. Positive for a rising
    /// aggressor; a falling one's is the same, negated.
    struct Pulse
    {
        /// @brief Samples, joined by straight lines: 0 at both ends and outside.
        std::vector<double> times;
        std::vector<double> volts;
        double peak = 0;
        double peak_time = 0;

        double at(double t) const;
        /// @brief at(), for times asked for near each other: `place` is where the
        /// last one was (any number at first).
        double at(double t, std::size_t &place) const;
        /// @brief How long it is above half its peak.
        double width() const;
    };

    /// @brief How the transient is stepped. Steps start at `first_step` of the
    /// ramp or of the network's slowest delay, whichever is shorter, after each
    /// corner of the ramp, and grow with the time since that corner.
    struct SolverOptions
    {
        double first_step = 1.0 / 50;
        /// @brief A step is at most this part of the time since the corner.
        double growth = 1.0 / 5;
        /// @brief The transient ends once every node is below this fraction of
        /// each receiver's peak (of a hundredth of the net's highest noise for a
        /// receiver with less).
        double tail = 0.01;
    };

    /// @brief A victim ready to be solved for any number of aggressors.
    /// Immutable, so several threads may share one.
    class VictimSolver
    {
    public:
        /// @brief Errors: a malformed network or driver resistance (STA-PAR-001).
        static Result<VictimSolver> of(const Victim &victim, const SolverOptions &options = {});

        /// @brief The noise at each of `receivers` from one aggressor whose
        /// voltage ramps through 1 V in `ramp` seconds (its canonical slew; 0 is a
        /// step). Couplings to nodes the driver doesn't reach are left out.
        /// Errors: a node out of range, a receiver the driver doesn't reach, a
        /// coupling larger than its node's capacitance, or a malformed value
        /// (STA-SI-001).
        Result<std::vector<Pulse>> noise(std::span<const Injection> aggressor, double ramp, std::span<const std::uint32_t> receivers) const;

    private:
        VictimSolver(const Victim &victim, const SolverOptions &options, parasitics::Topology topology);

        SolverOptions options_;
        parasitics::Topology topology_;
        parasitics::Elimination elimination_;
        std::vector<double> node_caps_; // per node of the network
        std::vector<double> caps_;      // per distinct node, by its place in the elimination
        double driver_siemens_ = 0;     // infinite for an ideal driver
        // The largest Elmore delay, the driver's resistance included.
        double slowest_ = 0;
    };

    /// @brief The noise pulse of a victim without wire resistance, in closed form.
    struct LumpedPulse
    {
        /// @brief Volts per volt the aggressor swings.
        double peak = 0;
        /// @brief From the start of the ramp: its end.
        double peak_time = 0;
        /// @brief How long it is above half its peak.
        double width = 0;
    };

    /// @brief The pulse on `ohms` to the rail and `other_farads` to ground, from
    /// an aggressor ramping through 1 V in `ramp` seconds (0: a step) behind `coupling_farads`.
    LumpedPulse lumped_pulse(double ohms, double coupling_farads, double other_farads, double ramp);
}
