#pragma once
// Which neighbours of a net are worth working out as aggressors (plan §5.10.1,
// STA-120).

#include "parasitics/cache.hpp"
#include "si/victim.hpp"

#include <cstddef>
#include <functional>
#include <vector>

namespace sta::si
{
    struct AggressorLimits
    {
        /// @brief crosstalk_min_share: least coupling over the victim's
        /// whole capacitance of one that counts on its own.
        double min_ratio = 0.03;
        /// @brief crosstalk_small_chance: how likely each of the smaller ones is taken to switch with
        /// the victim, for how many of them count together. 0: they are quiet.
        double small_chance = 0.1;
        bool operator==(const AggressorLimits &) const = default;
    };

    /// @brief One neighbour of a victim net.
    struct Aggressor
    {
        /// @brief `netlist::none` for the neighbours an RC estimate doesn't know,
        /// all together.
        netlist::Index net = netlist::none;
        /// @brief Its whole coupling to the victim, scaled (farads), and where.
        double farads = 0;
        std::vector<Injection> couplings;
    };

    struct Aggressors
    {
        std::vector<Aggressor> large, small;
    };

    /// @brief A net's aggressors, and those below `min_ratio`, which are left out with a
    /// `small_chance` of 0. Each by coupling, largest first (then by net), after the unknown ones.
    /// Coupling to a neighbour left out is capacitance to ground: `excluded(net)`, the net itself, or one
    /// that isn't in the design.
    /// `victim_farads` is the net's whole capacitance, pins and couplings
    /// (at their full value) included.
    Aggressors select_aggressors(const parasitics::NetRc &victim, const parasitics::ParasiticCache &cache, double victim_farads,
                                 const AggressorLimits &limits, const std::function<bool(netlist::Index)> &excluded = {});
}
