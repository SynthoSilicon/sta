#pragma once
// What the crosstalk and glitch calculators read of a scenario's nets: their
// networks as a victim, and their transitions, supplies and windows as an
// aggressor.

#include "delaycalc/delay_calc.hpp"
#include "parasitics/cache.hpp"
#include "search/arrivals.hpp"
#include "si/aggressors.hpp"
#include "si/exclusions.hpp"
#include "si/windows.hpp"
#include "util/error.hpp"

#include <memory>
#include <span>
#include <vector>

namespace sta::si
{
    struct CrosstalkOptions
    {
        AggressorLimits limits;
        WindowOptions windows;
        bool operator==(const CrosstalkOptions &) const = default;
    };

    /// @brief Reads what it is given, so that has to outlive it; safe to share
    /// between threads.
    class NetReader
    {
    public:
        /// @brief `root` is read while it is made only (the clock groups).
        NetReader(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals, const parasitics::ParasiticCache &parasitics,
                  const Exclusions &exclusions, const CrosstalkOptions &options);

        /// @brief Another set of them means other windows for every net.
        const Windows::Pairs &clock_pairs() const { return windows_.pairs(); }

    protected:
        struct Load
        {
            graph::EdgeId edge;
            std::uint32_t node;
        };
        // A net's RC in the early or late corner, or null.
        std::shared_ptr<const parasitics::NetRc> network(netlist::Index net, int mm) const;
        // A net edge's loads and their nodes in its driver's network.
        std::vector<Load> loads(graph::VertexId driver, const parasitics::NetRc &rc) const;
        // The capacitance at each node of the network, the pins' and every coupling
        // included. A reduced network is two nodes: the driver's, and everything else's.
        std::vector<double> capacitances(netlist::Index driver, const parasitics::NetRc &rc, int mm, int rf) const;
        // The network driven or held at the pin `driver` through `ohms`.
        Result<VictimSolver> solver(netlist::Index driver, const parasitics::NetRc &rc, std::span<const double> caps, double ohms) const;
        // An aggressor's noise at each of `loads`. Its couplings are moved to a reduced network's nodes.
        Result<std::vector<Pulse>> noise(const VictimSolver &solver, const parasitics::NetRc &rc, Aggressor &aggressor, double ramp, std::span<const Load> loads) const;
        // A leaf pin's supply, or 0 when not known.
        double supply(netlist::Index pin, int mm) const;
        // A net's supply: its first driver's, or 0 when not known.
        double swing(netlist::Index net, int mm) const;
        // The fastest transition of a net's drivers, early or late (either can be
        // where the two have their own RC corners), or 0 when none is known: an
        // input port without one, an ideal net.
        double sharpest(netlist::Index net, int rf) const;

        const parasitics::ParasiticCache &parasitics_;
        const Exclusions &exclusions_;
        CrosstalkOptions options_;
        Windows windows_;
        const delaycalc::DelayCalc &delays_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
    };
}
