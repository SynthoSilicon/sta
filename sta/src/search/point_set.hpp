#pragma once
// The objects a path query or a timing exception names, as vertices and clocks.

#include "search/clock_network.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <vector>

namespace sta::search
{
    /// @brief The transitions (or clock edges) an rf qualifier means: bit `rf`.
    inline std::uint8_t rf_mask(le::StaRiseFall rf)
    {
        return rf == le::StaRiseFall::BOTH ? 3 : rf == le::StaRiseFall::RISE ? 1u << delaycalc::rise : 1u << delaycalc::fall;
    }

    /// @brief Calls fn(vertex) for resolved pins and ports, every pin of cells and of
    /// nets; a pin with a load and a driver vertex gives both.
    template <typename Fn>
    void each_target_vertex(const graph::TimingGraph &graph, const sdc::CompiledTargets &targets, Fn fn)
    {
        const netlist::FlatNetlist &n = graph.netlist();
        auto pin = [&](netlist::Index p)
        {
            const graph::VertexId load = graph.vertex(p, false), driver = graph.vertex(p, true);
            fn(load);
            if (driver != load)
                fn(driver);
        };
        for (netlist::Index p : targets.pins)
            pin(p);
        for (netlist::Index i : targets.instances)
            for (netlist::Index k = 0; k < n.instances()[i].pin_count; ++k)
                pin(n.instances()[i].first_pin + k);
        for (netlist::Index net : targets.nets)
            for (netlist::Index p : n.nets()[net].pins)
                pin(p);
    }

    /// @brief Whether `v` is a register's or latch's output: a clock launches data there.
    bool launch_output(const graph::TimingGraph &graph, graph::VertexId v);

    /// @brief A set of objects paths go from, through or to.
    struct PointSet
    {
        /// @brief By vertex: bit `rf` for the transitions there. Empty: none.
        std::vector<std::uint8_t> vertices;
        /// @brief By clock: bit `edge` for its edges. Empty: none.
        std::vector<std::uint8_t> clocks;
        /// @brief By vertex, like `vertices`: registers' and latches' outputs named
        /// as pins, not by their cell. As a start they mean the paths launched
        /// through them, from the clock pin on.
        std::vector<std::uint8_t> outputs;

        /// @brief Resolved objects (pins, ports, cells for all their pins, nets
        /// for theirs, clocks), at one transition or both.
        static PointSet of(const ClockNetwork &network, const sdc::CompiledTargets &targets, le::StaRiseFall rf = le::StaRiseFall::BOTH);

        bool has(graph::VertexId v, int rf) const { return !vertices.empty() && (vertices[v] & (1u << rf)); }
        bool has_output(graph::VertexId v, int rf) const { return !outputs.empty() && (outputs[v] & (1u << rf)); }
        bool has_clock(int clock, int edge) const { return !clocks.empty() && clock >= 0 && (clocks[static_cast<std::size_t>(clock)] & (1u << edge)); }
    };
}
