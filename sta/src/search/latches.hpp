#pragma once
// Latches as the search sees them (plan §5.8.6, STA-064): which enable pin
// opens the way from a data pin to an output, and which of a clock's edges
// open and close it. arrivals.hpp passes data on through open latches and
// slacks.hpp checks it at their data pins; both take the edges from here.

#include "graph/timing_graph.hpp"
#include "search/clock_network.hpp"

#include <vector>

namespace sta::search
{
    /// @brief An enable pin that opens a latch's data-to-output arc.
    struct LatchEnable
    {
        graph::VertexId pin = graph::none;
        /// @brief The transition there that opens the latch; the other closes it.
        int opening = 0;

        friend auto operator<=>(const LatchEnable &, const LatchEnable &) = default;
    };

    /// @brief The enables of a latch's data-to-output arc (Edge::latch_d_q): the
    /// clock pins that launch the output and, where the data pin has checks,
    /// that one of them is against (a scan latch has an enable for each data
    /// pin).
    std::vector<LatchEnable> latch_enables(const graph::TimingGraph &graph, graph::EdgeId d_q);
    /// @brief The enables a data pin's checks are against; empty for a pin that
    /// isn't a latch's.
    std::vector<LatchEnable> latch_enables_of(const graph::TimingGraph &graph, graph::VertexId data);

    /// @brief The clock's edge that opens a latch which its edge `closes` closes;
    /// -1 when none does. The same edge does both only through a pulse generator.
    int opening_edge(const ClockPoint &enable, int closes, int opening);
}
