#pragma once
// A net's RC network as delay calculation sees it from one of its drivers.

#include "netlist/flat_netlist.hpp"
#include "parasitics/cache.hpp"
#include "util/error.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace sta::delaycalc
{
    /// @brief The network itself, or a reduced-only net's pi model as two nodes
    /// (the driver, and every other pin).
    struct RcView
    {
        const parasitics::NetRc &rc;
        netlist::Index driver;

        /// @brief Whether a net with such an RC is timed with resistance.
        static bool resistive(const parasitics::NetRc &rc) { return !rc.res_a.empty() || rc.reduced_only(); }

        std::optional<std::uint32_t> node(netlist::Index pin) const
        {
            if (rc.reduced_only())
                return pin == driver ? 0u : 1u;
            return rc.node_of(pin);
        }
        std::vector<double> wire_caps(double coupling_factor) const
        {
            std::vector<double> caps = rc.ground_caps(coupling_factor);
            if (!rc.reduced_only())
                return caps;
            double couplings = 0;
            for (double c : caps)
                couplings += c;
            return {rc.reduced->c_near, rc.reduced->c_far + couplings};
        }
        Result<parasitics::Moments> moments(std::uint32_t at, const std::vector<double> &caps) const
        {
            if (!rc.reduced_only())
                return rc.moments(at, caps);
            const std::uint32_t a[] = {0}, b[] = {1};
            const double ohms[] = {rc.reduced->r}; // scaled already
            return parasitics::moments(2, {.a = a, .b = b, .ohms = ohms}, caps, at);
        }
    };
}
