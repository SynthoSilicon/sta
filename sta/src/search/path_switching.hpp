#pragma once
// What the crosstalk on one path's nets goes by (plan §5.9.5): the path switches each at a time of its own,
// where the graph has to take every time any path does.

#include "graph/timing_graph.hpp"

#include <compare>
#include <functional>
#include <optional>

namespace sta::search
{
    /// @brief When and how fast a path switches a net's driver.
    struct PathSwitching
    {
        /// @brief The clock edge that launches it, and its earliest and latest arrival after that (they
        /// differ in statistical timing).
        int clock = -1;
        int clock_edge = 0;
        double first = 0;
        double last = 0;
        /// @brief Canonical.
        double slew = 0;
        auto operator<=>(const PathSwitching &) const = default;
    };

    /// @brief What crosstalk adds to a net edge's delay and to the canonical slew at its end.
    struct PathNoise
    {
        double delay = 0;
        double slew = 0;
    };

    /// @brief That of a net edge, early or late, for the transition `rf`; none where it isn't known.
    using PathCrosstalk = std::function<std::optional<PathNoise>(graph::EdgeId edge, int mm, int rf, const PathSwitching &own)>;
}
