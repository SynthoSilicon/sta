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
        /// whole capacitance.
        double min_ratio = 0.03;
        /// @brief crosstalk_max_neighbours, unknown neighbours apart.
        int most = 10;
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

    /// @brief A net's aggressors: the known ones by coupling, largest first
    /// (then by net), after the unknown ones. Coupling to a neighbour left out is
    /// capacitance to ground: too small, one too many, `excluded(net)`, the net
    /// itself, or one that isn't in the design.
    /// `victim_farads` is the net's whole capacitance, pins and couplings
    /// (at their full value) included.
    std::vector<Aggressor> select_aggressors(const parasitics::NetRc &victim, const parasitics::ParasiticCache &cache, double victim_farads,
                                             const AggressorLimits &limits, const std::function<bool(netlist::Index)> &excluded = {});
}
