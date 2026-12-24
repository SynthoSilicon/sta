#pragma once
// Which clocks set_clock_groups keeps apart: no path between them is timed.

#include "search/clock_network.hpp"

#include <cstdint>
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

    /// @brief The indices of the clocks with these names; others are left out.
    std::vector<int> clock_indices(const ClockNetwork &network, std::span<const std::string> names);
}
