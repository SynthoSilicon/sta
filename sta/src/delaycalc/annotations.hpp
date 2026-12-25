#pragma once
// What the user gives in place of a calculated delay, transition or library
// check, or adds to it (StaAnnotatedDelay, StaAnnotatedTransition and
// StaAnnotatedCheck, plan §5.7.8), found in one timing graph.
//
// Per case (early or late, and the transition at the end) the scenario's last
// absolute annotation replaces the calculated value, and every incremental one is
// added, whatever the order. An absolute delay or check is derated as the
// calculated one is; increments aren't. What crosstalk adds comes on top.

#include "graph/timing_graph.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace sta::delaycalc
{
    struct Annotations
    {
        /// @brief An edge's delay, or a check's time. [min_max][rf]: the transition at
        /// the edge's end, or the checked data's; early is a hold side, late a setup one.
        struct Given
        {
            /// @brief The graph's edge, or index into TimingGraph::checks().
            std::uint32_t id = graph::none;
            /// @brief Instead of the calculated one; NaN: none is given.
            double value[2][2];
            /// @brief Added to it.
            double added[2][2] = {};
            /// @brief Whether a case is given or added to.
            bool any(int mm, int rf) const { return value[mm][rf] == value[mm][rf] || added[mm][rf] != 0; }
        };
        struct Transition
        {
            graph::VertexId vertex = graph::none;
            /// @brief As the user gives it, between the transition_*_pct; NaN: none.
            double value[2][2];
        };
        /// @brief Each edge, check and vertex once, in order.
        std::vector<Given> delays, checks;
        std::vector<Transition> transitions;

        const Given *delay(graph::EdgeId e) const { return find(delays, e); }
        const Given *check(std::uint32_t c) const { return find(checks, c); }
        /// @brief That transition, or NaN.
        double transition(graph::VertexId v, int mm, int rf) const;

        /// @brief A scenario's, or null when it has none. One whose pins no arc of the
        /// graph joins any more is left out and reported (STA-DLY-009).
        static std::shared_ptr<const Annotations> read(const le::Root &root, le::StaScenarioId scenario, const graph::TimingGraph &graph,
                                                       util::MessageLog *messages);

    private:
        static const Given *find(const std::vector<Given> &in, std::uint32_t id);
    };
}
