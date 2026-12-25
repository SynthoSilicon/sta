#pragma once
// Clock propagation, the part that needs no delays (plan §5.8.2, STA-060):
// each clock of a mode with its waveform (generated clocks' derived from
// their masters, in dependency order) and its latency settings, and where it
// goes: from its sources through combinational cells, by their arcs' senses,
// to register clock pins. Built once per mode from the timing graph and the
// compiled constraints; search::ClockArrivals adds a scenario's delays.
//
// Immutable once built: share it.

#include "delaycalc/delay_calc.hpp"
#include "graph/timing_graph.hpp"
#include "sdc/compiled.hpp"
#include "search/mode_arcs.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::search
{
    /// @brief A value per (early/late, rise/fall); NaN for a case not set.
    using Cases = std::array<std::array<double, 2>, 2>;

    /// @brief Which clock edges arrive as which transitions: bit
    /// `2 * edge + rf`, where `edge` is the clock's own edge at its source
    /// (rise, fall) and `rf` the transition it makes here. A buffer passes
    /// rise as rise and fall as fall (0b1001), an inverter swaps them
    /// (0b0110), an XOR makes all four.
    using Reach = std::uint8_t;
    inline constexpr Reach reach_bit(int edge, int rf) { return static_cast<Reach>(1u << (2 * edge + rf)); }
    inline constexpr Reach reach_positive = reach_bit(0, 0) | reach_bit(1, 1);
    inline constexpr Reach reach_negative = reach_bit(0, 1) | reach_bit(1, 0);

    /// @brief One clock at one vertex.
    struct ClockPoint
    {
        graph::VertexId vertex = graph::none;
        Reach reach = 0;
        /// @brief One of the clock's sources: it starts here.
        bool source = false;
        /// @brief Delays are computed from here on (set_propagated_clock on
        /// the clock, or on a pin at or before this one); else the network is ideal.
        bool propagated = false;
        /// @brief A network latency set on this very pin: a computed part
        /// before it no longer counts.
        bool restart = false;
        /// @brief A register, latch or clock-gating clock pin.
        bool sink = false;
        /// @brief On the clock network: it leads to a sink or to a generated
        /// clock. Otherwise the clock is used as data here (a register's D
        /// pin, an output port).
        bool clock_path = false;
        /// @brief The ideal network latency for sinks from here on
        /// ([early/late][transition at the sink]).
        double latency[2][2] = {};

        bool operator==(const ClockPoint &) const = default;
        bool reaches(int edge, int rf) const { return reach & reach_bit(edge, rf); }
    };

    /// @brief How a generated clock's edges get from its master's -source pin
    /// to one of its own sources.
    struct SourcePath
    {
        /// @brief The vertices on the way, by level: the -source pin first,
        /// the generated clock's source last. Empty when there is no path.
        std::vector<graph::VertexId> vertices;
        /// @brief Through registers (a divider), not only combinational cells.
        bool through_register = false;
        /// @brief Which (master edge, transition here) launch each generated
        /// edge, as Reach bits: [rise, fall].
        Reach launch[2] = {};

        bool operator==(const SourcePath &) const = default;
    };

    struct Clock
    {
        std::string name;
        le::StaClockId id;
        /// @brief False for a generated clock whose waveform can't be worked
        /// out (no master, a cycle): it is on the network but has no edges.
        bool valid = true;
        double period = 0;
        /// @brief Edge times, rising first.
        std::vector<double> waveform;
        bool generated = false;
        bool combinational = false;
        /// @brief Its edges, or its master's, are moved from the source edges they
        /// come from (-edge_shift).
        bool shifted = false;
        /// @brief Its master, as an index into clocks(); -1 for none.
        int master = -1;
        /// @brief Its -source pin's vertex.
        graph::VertexId master_vertex = graph::none;
        /// @brief Its sources' vertices, in order (none for a virtual clock).
        std::vector<graph::VertexId> sources;
        /// @brief Per source: the way from the master (generated clocks).
        std::vector<SourcePath> paths;
        /// @brief set_propagated_clock on the clock.
        bool propagated = false;
        /// @brief set_clock_latency -source on each source's pin, else on
        /// the clock ([source][early/late][clock edge]); one entry for a
        /// virtual clock. NaN where not set: 0, or for a generated clock
        /// what its master's network gives.
        std::vector<Cases> source_latency;
        /// @brief How much of each source_latency is set_clock_latency
        /// -dynamic: it differs from cycle to cycle. 0 where not set.
        std::vector<Cases> source_dynamic;
        /// @brief set_clock_latency on the clock (0 where not set): the
        /// ideal network latency, by the transition at the sink.
        Cases network_latency{};
        /// @brief set_clock_transition (NaN where not set).
        Cases transition{};

        bool is_virtual() const { return sources.empty(); }
    };

    /// @brief A combinational cell that gates a clock (plan §5.8.6): one input
    /// gets the clock, another only data. Integrated clock-gating cells have
    /// their own checks and aren't listed.
    struct ClockGate
    {
        enum class Active : std::uint8_t
        {
            high,    ///< AND-type: the enable matters only while the clock is high
            low,     ///< OR-type: only while it is low
            unknown, ///< neither (a mux, an XOR, no function)
        };
        netlist::Index instance = netlist::none;
        graph::VertexId clock_pin = graph::none;
        graph::VertexId enable_pin = graph::none;
        graph::VertexId output = graph::none;
        Active active = Active::unknown;

        bool operator==(const ClockGate &) const = default;
    };

    /// @brief How an edge passes a clock on.
    enum class ClockEdge : std::uint8_t
    {
        none,          ///< it doesn't (a check, a latch's D -> Q, a broken loop)
        combinational, ///< a net, or a combinational or three-state arc
        sequential,    ///< a register's clock to output
        preset_clear,  ///< it doesn't, but data passes (timing_enable_preset_clear_arcs)
    };

    class ClockNetwork
    {
    public:
        /// @brief Propagates every clock of `sdc`'s mode. `root` is read while
        /// it runs (the constraint objects); nothing is kept from it.
        /// Problems with generated clocks and settings go to `messages`
        /// (STA-SRC-001…010, 012). `previous`: a network it may turn out the
        /// same as (same_content()). Its points are taken where no clock gets to
        /// what differs between the graphs (followed()).
        static std::shared_ptr<const ClockNetwork> build(const le::Root &root, std::shared_ptr<const sdc::CompiledSdc> sdc,
                                                         ModeGraph mode, util::Executor *executor = nullptr, util::MessageLog *messages = nullptr,
                                                         const ClockNetwork *previous = nullptr);

        /// @brief Whether the two differ at most in sdc_ptr() and in parts of the
        /// graph no clock gets to, or in which drivers its edges come from: most
        /// edits don't change where the clocks go or when.
        bool same_content(const ClockNetwork &other) const { return content_ == other.content_; }

        /// @brief Whether build() took the points of `previous`.
        bool followed() const { return followed_; }

        const graph::TimingGraph &graph() const { return *graph_; }
        const std::shared_ptr<const graph::TimingGraph> &graph_ptr() const { return graph_; }
        const std::shared_ptr<const sdc::CompiledSdc> &sdc_ptr() const { return sdc_; }
        const std::shared_ptr<const ModeArcs> &arcs_ptr() const { return arcs_; }
        /// @brief clock_edge() and clock_transitions() in this mode: without what
        /// case analysis and set_disable_timing block (ModeArcs).
        ClockEdge edge_kind(graph::EdgeId edge) const;
        delaycalc::Transitions transitions(graph::EdgeId edge) const;
        /// @brief The clocks in the order the SDC made them (CompiledSdc::clocks()).
        const std::vector<Clock> &clocks() const { return clocks_; }
        /// @brief A clock's index, or -1.
        int clock(std::string_view name) const;
        /// @brief Valid clocks by rank: a generated clock comes in a later
        /// rank than its master.
        const std::vector<std::vector<int>> &ranks() const { return ranks_; }

        /// @brief A clock's points, by level then vertex.
        std::span<const ClockPoint> points(int clock) const { return points_[static_cast<std::size_t>(clock)]; }
        /// @brief A clock's point at a vertex, or -1.
        int point(int clock, graph::VertexId v) const;
        /// @brief (clock, point) of every clock at a vertex, in clock order.
        struct At
        {
            int clock;
            int point;
            bool operator==(const At &) const = default;
        };
        std::span<const At> at(graph::VertexId v) const
        {
            return std::span(at_).subspan(at_offsets_[v], at_offsets_[v + 1] - at_offsets_[v]);
        }
        /// @brief Whether a clock is defined at a vertex: others stop there.
        bool is_clock_source(graph::VertexId v) const { return is_source_[v]; }

        /// @brief Cells that gate a clock with data, in the order of their enable pins.
        const std::vector<ClockGate> &gates() const { return gates_; }
        /// @brief Those a pin enables.
        std::span<const ClockGate> gates_at(graph::VertexId enable) const
        {
            const auto found = std::ranges::equal_range(gates_, enable, {}, &ClockGate::enable_pin);
            return {found.begin(), found.end()};
        }

        /// @brief The slews of the ideal clock network, for delay calculation:
        /// set_clock_transition at sinks, the ideal value elsewhere.
        std::vector<delaycalc::IdealSlew> ideal_slews() const;

    private:
        friend class ClockBuilder;
        std::shared_ptr<const graph::TimingGraph> graph_;
        std::shared_ptr<const sdc::CompiledSdc> sdc_;
        std::shared_ptr<const ModeArcs> arcs_;
        std::vector<Clock> clocks_;
        std::vector<std::vector<int>> ranks_;
        std::vector<std::vector<ClockPoint>> points_;
        std::vector<std::uint32_t> at_offsets_;
        std::vector<At> at_;
        std::vector<std::uint8_t> is_source_;
        std::vector<ClockGate> gates_;
        // Shared by networks with the same_content().
        std::shared_ptr<const int> content_;
        bool followed_ = false;
        bool equal(const ClockNetwork &other) const;
    };

    /// @brief By its arc's type alone, in any mode.
    ClockEdge clock_edge(const graph::TimingGraph &graph, graph::EdgeId edge);
    /// @brief The transitions an edge clock_edge() lets through passes on.
    delaycalc::Transitions clock_transitions(const graph::TimingGraph &graph, const graph::Edge &edge);
}
