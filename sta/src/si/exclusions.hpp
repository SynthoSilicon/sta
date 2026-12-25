#pragma once
// The neighbours the user says don't disturb a net (StaCrosstalkIgnore, plan
// §5.10.1).

#include "netlist/flat_netlist.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace sta::si
{
    /// @brief One scenario's StaCrosstalkIgnore objects, on a linked netlist. Keeps
    /// neither; safe to share between threads.
    class Exclusions
    {
    public:
        Exclusions() = default;
        /// @brief A net that is gone or not in the netlist is left out, with a
        /// warning (STA-SI-002).
        Exclusions(const le::Root &root, le::StaScenarioId scenario, const netlist::FlatNetlist &netlist, util::MessageLog *messages = nullptr);

        bool excluded(netlist::Index victim, netlist::Index aggressor) const;
        bool empty() const { return of_.empty(); }
        bool operator==(const Exclusions &) const = default;

    private:
        std::vector<std::vector<netlist::Index>> aggressors_;                    // per exclusion, sorted
        std::unordered_map<netlist::Index, std::vector<std::uint32_t>> of_; // per victim, the exclusions it is in
    };
}
