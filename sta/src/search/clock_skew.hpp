#pragma once
// The pins where a clock makes registers and latches do something, and when it gets
// there: for clock skew.

#include "search/clock_arrivals.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sta::search
{
    /// @brief Which transitions at each vertex make a register or latch there do something.
    struct ClockTriggers
    {
        /// @brief Bit per transition: its output follows; data is checked there, by early/late.
        std::vector<std::uint8_t> launch, capture[2];

        explicit ClockTriggers(const ClockNetwork &network);
        bool any(graph::VertexId v, int rf) const { return (launch[v] | capture[0][v] | capture[1][v]) & (1u << rf); }
    };

    /// @brief One edge of a clock at a pin where it triggers something.
    struct ClockSink
    {
        graph::VertexId vertex = graph::none;
        /// @brief The clock's point there, and the transition.
        int point = -1;
        int rf = 0;
        /// @brief After the clock's own edge.
        double early = 0, late = 0;
    };
    std::vector<ClockSink> clock_sinks(const ClockArrivals &arrivals, const ClockTriggers &triggers, int clock, int edge);
    /// @brief How many pins they are: one may do something at both of its transitions.
    std::size_t pin_count(const std::vector<ClockSink> &sinks);
}
