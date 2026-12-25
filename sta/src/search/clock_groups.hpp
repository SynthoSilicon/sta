#pragma once
// Which clocks set_clock_groups keeps apart: no path between them is timed.

#include "search/clock_network.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace sta::search
{
    class ClocksApart
    {
    public:
        ClocksApart() = default;
        /// @brief `root` is only read while it runs.
        ClocksApart(const le::Root &root, const ClockNetwork &network);

        bool operator==(const ClocksApart &) const = default;
        bool operator()(int from, int to) const { return apart_[static_cast<std::size_t>(from) * n_ + static_cast<std::size_t>(to)]; }

    private:
        std::size_t n_ = 0;
        std::vector<std::uint8_t> apart_; // by [clock][clock]
    };

    /// @brief Calls fn(groups, clock, other) for each two clocks a set_clock_groups
    /// puts in different groups, both ways round. `root` is only read while it runs.
    void for_each_clock_group_pair(const le::Root &root, const ClockNetwork &network,
                                   const std::function<void(const le::StaClockGroupsData &, int, int)> &fn);

    /// @brief The indices of the clocks with these names; others are left out.
    std::vector<int> clock_indices(const ClockNetwork &network, std::span<const std::string> names);
}
