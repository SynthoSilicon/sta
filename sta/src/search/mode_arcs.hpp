#pragma once
// Which transitions each timing edge passes in one mode (plan §5.8.3,
// STA-061): case analysis and tie cells make pins constant, constants go
// forward through Liberty functions, and what they block is disabled, with
// what set_disable_timing names. Built once per mode from the timing graph and
// the compiled constraints, before clocks and delays, which both follow it.
//
// Immutable once built: share it.

#include "graph/timing_graph.hpp"
#include "sdc/compiled.hpp"
#include "upf/voltages.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sta::search
{
    /// @brief Transition pairs an edge passes: bit `2 * in + out` (rise 0, fall 1).
    using Passes = std::uint8_t;
    inline constexpr Passes pass_bit(int in, int out) { return static_cast<Passes>(1u << (2 * in + out)); }
    inline constexpr Passes pass_all = 0b1111;

    /// @brief Why an arc isn't timed in a mode.
    struct ArcCut
    {
        enum class Why : std::uint8_t
        {
            none,         ///< it is timed
            disabled,     ///< set_disable_timing (`by`)
            constant,     ///< one of its pins is constant (`pin`)
            condition,    ///< constants at its cell's other pins, or the one transition a pin makes, leave nothing to pass
            loop,         ///< the place where a combinational loop is cut
            off,          ///< the supply of one of its pins (`pin`) is off in the mode's power state
            preset_clear, ///< a preset or clear arc, without async_pin_to_output_paths
        };
        Why why = Why::none;
        graph::VertexId pin = graph::none;
        le::StaDisableTimingId by;
    };
    struct ArcCuts
    {
        /// @brief By edge, and by check.
        std::vector<ArcCut> edges, checks;
    };

    class ModeArcs
    {
    public:
        /// @brief `leaves`: the cells the graph's leaves have, for set_disable_timing
        /// on library cells. `sdc` may be null (no constraints: tie cells only). `root` is
        /// read while it runs; nothing is kept from it. Objects no longer in
        /// the design are reported as STA-SRC-011. `preset_clear`: data passes
        /// preset and clear arcs (async_pin_to_output_paths). `power`: the mode's power
        /// state, null for none. Pins whose supply is off make no transition, and an
        /// isolation cell whose signal comes from one is enabled.
        static std::shared_ptr<const ModeArcs> build(const le::Root &root, const sdc::CompiledSdc *sdc, const graph::TimingGraph &graph, const netlist::LeafCells &leaves,
                                                     util::MessageLog *messages = nullptr, bool preset_clear = false, const power::PowerState *power = nullptr);
        /// @brief Why each arc that build() disables, or `graph` cuts a loop at, is; where there
        /// are several reasons, the user's own command first. The same arguments as build()'s.
        static ArcCuts cuts(const le::Root &root, const sdc::CompiledSdc *sdc, const graph::TimingGraph &graph, const netlist::LeafCells &leaves, bool preset_clear = false, const power::PowerState *power = nullptr);

        /// @brief The transitions an edge may pass; its arc may have fewer.
        Passes passes(graph::EdgeId e) const { return (*passes_)[e]; }
        const std::shared_ptr<const std::vector<Passes>> &passes_ptr() const { return passes_; }
        /// @brief Passes nothing: disabled by the user, by a constant, or a
        /// preset or clear arc without async_pin_to_output_paths.
        bool disabled(graph::EdgeId e) const { return (*passes_)[e] == 0; }
        /// @brief Whether a library cell is disabled, so that the leaves' cells count.
        bool by_library_cell() const { return by_library_cell_; }
        bool check_disabled(std::uint32_t check) const { return checks_[check]; }
        /// @brief A vertex's constant value, if it has one.
        std::optional<bool> value(graph::VertexId v) const
        {
            return values_[v] < 0 ? std::nullopt : std::optional<bool>(values_[v] != 0);
        }
        /// @brief Whether a vertex can make a transition: not when it is
        /// constant, nor the other one where the case is rising or falling.
        bool makes(graph::VertexId v, int rf) const { return makes_[v] & (1u << rf); }

        /// @brief Whether a pin's supply is off in the mode's power state.
        bool off(graph::VertexId v) const { return !off_.empty() && off_[v] == is_off; }
        /// @brief Whether it is the enable of an isolation cell that holds the signal of a supply that is off.
        bool isolates(graph::VertexId v) const { return !off_.empty() && off_[v] == is_isolating; }

        /// @brief Whether they are the same, of what the graphs have in common where
        /// they differ by `changes`.
        bool same_as(const ModeArcs &other, const graph::GraphChanges &changes = {}) const
        {
            using Changes = graph::GraphChanges;
            const auto by_vertex = [&](const auto &a, const auto &b) { return Changes::same(a, b, changes.vertices, changes.gone_vertices); };
            return Changes::same(*passes_, *other.passes_, changes.edges, changes.gone_edges) && Changes::same(checks_, other.checks_, changes.checks) &&
                   by_vertex(values_, other.values_) && by_vertex(makes_, other.makes_) && off_.empty() == other.off_.empty() && (off_.empty() || by_vertex(off_, other.off_));
        }

    private:
        friend class ModeArcsBuilder;
        std::shared_ptr<const std::vector<Passes>> passes_;
        bool by_library_cell_ = false;
        std::vector<std::uint8_t> checks_;
        std::vector<std::int8_t> values_; // -1: not constant
        std::vector<std::uint8_t> makes_; // bit per transition
        static constexpr std::uint8_t is_off = 1, is_isolating = 2;
        std::vector<std::uint8_t> off_; // empty: no supply is off
    };

    /// @brief A mode's edges and the graph to walk them on.
    struct ModeGraph
    {
        /// @brief The design's timing graph; or, where the mode's disabled edges
        /// already break a combinational loop or its constants hold a latch open, a
        /// copy levelized with them (the same vertex and edge ids).
        std::shared_ptr<const graph::TimingGraph> graph;
        std::shared_ptr<const ModeArcs> arcs;
    };
    ModeGraph mode_graph(std::shared_ptr<const graph::TimingGraph> graph, std::shared_ptr<const ModeArcs> arcs);
}
