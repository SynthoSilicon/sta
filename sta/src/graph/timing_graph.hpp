#pragma once
// The timing graph (plan §5.3): one vertex per flat pin (two for a
// bidirectional one), cell-arc and net-arc edges in CSR adjacency with an
// overflow list for insertions and tombstones for deletions, and check arcs
// kept apart on their constrained vertex. Corner bindings map each edge to
// its arc in every corner's libraries.

#include "netlist/flat_netlist.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace sta::delaycalc
{
    class InterpolatedCells;
}

namespace sta::graph
{
    using VertexId = std::uint32_t;
    using EdgeId = std::uint32_t;
    inline constexpr std::uint32_t none = std::numeric_limits<std::uint32_t>::max();

    struct Vertex
    {
        netlist::Index pin = netlist::none;
        /// @brief The driver side of a bidirectional pin; false for its load
        /// side and for every other pin.
        bool driver_side = false;
        /// @brief Drives a net: a cell output, the driver side of an inout,
        /// or a top input port (a startpoint).
        bool drives = false;
        /// @brief Loads a net: a cell input, the load side of an inout, or a
        /// top output port (an endpoint). A deleted leaf's pin does neither.
        bool loads = false;
    };

    enum class EdgeKind : std::uint8_t
    {
        cell,
        net,
    };

    struct Edge
    {
        VertexId from = none;
        VertexId to = none;
        EdgeKind kind = EdgeKind::net;
        /// @brief A cell edge's arc: index into its instance's corner-0
        /// cell's arcs; -1 for a net edge.
        int arc = -1;
        /// @brief A latch's data-to-output arc (D to Q): levelization and
        /// propagation treat it apart (time borrowing).
        bool latch_d_q = false;
        /// @brief Deleted, with a leaf or its driver: no iteration gives it, and it may lead from
        /// anywhere. Going over edges() has to skip it.
        bool removed = false;
        /// @brief Disabled by levelize() to break a combinational loop.
        bool loop_break = false;
    };

    /// @brief A combinational loop and the edge disabled to break it.
    struct LoopBreak
    {
        EdgeId edge = none;
        /// @brief The loop's vertices (its strongly connected component), in id order.
        std::vector<VertexId> vertices;
    };

    /// @brief A timing check on its constrained pin (setup, hold, recovery,
    /// removal, skew, non-sequential, nochange, minimum pulse width and
    /// period): never walked by propagation.
    struct CheckArc
    {
        VertexId constrained = none;
        /// @brief The related (clock) pin; none for a pulse width or period
        /// check with no related pin.
        VertexId related = none;
        netlist::Index instance = netlist::none;
        int arc = -1;
    };

    struct GraphStats
    {
        std::size_t vertices = 0;
        std::size_t cell_edges = 0;
        std::size_t net_edges = 0;
        std::size_t checks = 0;
        std::size_t latch_edges = 0;
    };

    class TimingGraph
    {
    public:
        /// @brief Builds the graph of `netlist` (kept alive by the graph).
        static std::shared_ptr<TimingGraph> build(std::shared_ptr<const netlist::FlatNetlist> netlist, util::Executor *executor = nullptr);
        /// @brief build() and levelize(), from `last`, a graph levelized with nothing
        /// disabled, of a netlist that `netlist` followed from or the other way
        /// round. Null when it takes a new graph: where a combinational loop is
        /// broken, a pin has more drivers than the last build() saw, or a leaf deleted
        /// or brought back has timing checks or is a latch.
        static std::shared_ptr<TimingGraph> follow(const TimingGraph &last, std::shared_ptr<const netlist::FlatNetlist> netlist);

        const netlist::FlatNetlist &netlist() const { return *netlist_; }
        const std::shared_ptr<const netlist::FlatNetlist> &netlist_ptr() const { return netlist_; }
        const std::vector<Vertex> &vertices() const { return vertices_; }
        const std::vector<Edge> &edges() const { return edges_; }
        /// @brief How many edges() aren't removed.
        std::size_t live_edges() const { return edges_.size() - removed_; }
        /// @brief How many vertices() aren't a deleted leaf's. Counts them.
        std::size_t live_vertices() const;
        const std::vector<CheckArc> &checks() const { return checks_; }
        GraphStats stats() const;

        /// @brief A pin's vertex: its only one, or for a bidirectional pin
        /// its driver side (`driver_side`) or load side.
        VertexId vertex(netlist::Index pin, bool driver_side = false) const;
        /// @brief The vertex an arc leaves from its from-pin, or enters at its to-pin.
        VertexId arc_from_vertex(netlist::Index pin) const { return vertex(pin, false); }
        VertexId arc_to_vertex(netlist::Index pin) const { return vertex(pin, true); }

        /// @brief Calls fn(EdgeId) for each live edge out of (into) `v`:
        /// CSR order, then insertions in order.
        template <typename Fn>
        void for_each_out(VertexId v, Fn &&fn) const
        {
            visit(out_offsets_, out_edges_, out_overflow_, v, fn);
        }
        template <typename Fn>
        void for_each_in(VertexId v, Fn &&fn) const
        {
            visit(in_offsets_, in_edges_, in_overflow_, v, fn);
        }
        std::vector<EdgeId> out_edges(VertexId v) const;
        std::vector<EdgeId> in_edges(VertexId v) const;
        /// @brief The checks constrained at `v`, as indices into checks().
        std::span<const std::uint32_t> checks_at(VertexId v) const;

        /// @brief Inserts an edge (incremental updates): into the overflow
        /// lists, compacting when they pass 5 % of the edges.
        EdgeId add_edge(Edge edge);
        /// @brief Deletes an edge: a tombstone until compaction.
        void remove_edge(EdgeId edge);
        /// @brief Makes a latch's data-to-output arc an ordinary one: its enable
        /// is always on. Levelize again afterwards.
        void hold_open(EdgeId edge) { edges_[edge].latch_d_q = false; }
        /// @brief Rebuilds the CSR arrays from the live edges, dropping
        /// tombstones (edge ids are kept: removed edges stay as holes).
        void compact();
        /// @brief Edges in the overflow lists, and tombstones not yet compacted.
        std::size_t overflow_size() const { return overflow_count_; }
        std::size_t tombstones() const { return tombstones_; }

        /// @brief Levelizes (plan §5.3, STA-022): breaks every combinational
        /// loop (iterative Tarjan; per strongly connected component, the
        /// lowest-id edge entering its lowest-id vertex from inside it, until
        /// none is left; reported as STA-GRF-005), then levels each vertex by
        /// the longest path from a source (Kahn). Delay edges only: not check
        /// arcs, latch D->Q edges, removed edges or those `disabled[edge]`
        /// marks (a user's disable that already breaks a loop wins).
        void levelize(std::span<const std::uint8_t> disabled = {}, util::MessageLog *messages = nullptr, util::Executor *executor = nullptr);
        /// @brief Reports each loop_breaks() entry as STA-GRF-005.
        void report_loops(util::MessageLog &messages) const;
        bool levelized() const { return !level_.empty() || vertices_.empty(); }
        /// @brief Whether levelization walks this edge.
        bool is_delay_edge(EdgeId edge, std::span<const std::uint8_t> disabled = {}) const;
        std::uint32_t level(VertexId v) const { return level_[v]; }
        /// @brief Levels 0 .. level_count() - 1.
        std::uint32_t level_count() const { return level_offsets_.empty() ? 0 : static_cast<std::uint32_t>(level_offsets_.size() - 1); }
        /// @brief The vertices of one level, in id order.
        std::span<const VertexId> level_vertices(std::uint32_t level) const;
        const std::vector<LoopBreak> &loop_breaks() const { return loop_breaks_; }

    private:
        // Adds the vertices of the pins from `pin` on, and the edges and checks of
        // the instances from `instance` on. `each_driver(net, fn)`: the net's, in pin order.
        void add_vertices(netlist::Index pin);
        void set_sides(VertexId v);
        // The edges into the vertices [first, end), which are next to each other.
        std::pair<EdgeId, EdgeId> edges_into(VertexId first, VertexId end) const;
        template <typename EachDriver>
        void add_load(netlist::Index pin, EachDriver &each_driver, std::vector<Edge> &edges) const;
        template <typename EachDriver>
        void add_instances(netlist::Index instance, netlist::Index end, EachDriver &each_driver, std::vector<Edge> &edges, std::vector<CheckArc> &checks) const;
        void compact(util::Executor *executor);
        void index_checks();
        void index_levels();
        // Kahn: each vertex's level; false when some are on or after a loop.
        bool find_levels(std::span<const std::uint8_t> disabled, util::Executor *executor);
        // Brings the levels up to date where the edges into `changed` are others;
        // false when there is a loop.
        bool relevelize(std::span<const VertexId> changed);

        template <typename Fn>
        void visit(const std::vector<std::uint32_t> &offsets, const std::vector<EdgeId> &csr,
                   const std::unordered_map<VertexId, std::vector<EdgeId>> &overflow, VertexId v, Fn &fn) const
        {
            for (std::uint32_t i = offsets[v]; i < offsets[v + 1]; ++i)
                if (!edges_[csr[i]].removed)
                    fn(csr[i]);
            if (auto it = overflow.find(v); it != overflow.end())
                for (EdgeId e : it->second)
                    if (!edges_[e].removed)
                        fn(e);
        }

        std::shared_ptr<const netlist::FlatNetlist> netlist_;
        std::vector<Vertex> vertices_;
        // The first vertex of each pin; a bidirectional pin's driver side follows it.
        std::vector<VertexId> pin_vertex_;
        std::vector<Edge> edges_;
        std::size_t removed_ = 0;
        std::vector<CheckArc> checks_;
        std::vector<std::uint32_t> out_offsets_, in_offsets_, check_offsets_;
        std::vector<EdgeId> out_edges_, in_edges_;
        std::vector<std::uint32_t> check_index_;
        std::unordered_map<VertexId, std::vector<EdgeId>> out_overflow_, in_overflow_;
        std::size_t overflow_count_ = 0;
        std::size_t tombstones_ = 0;
        std::vector<std::uint32_t> level_;
        std::vector<std::uint32_t> level_offsets_;
        std::vector<VertexId> level_vertices_;
        std::vector<LoopBreak> loop_breaks_;
    };

    /// @brief What differs between two graphs of netlists that followed from one link,
    /// for what is brought up to date from a result of the other. By default, nothing.
    struct GraphChanges
    {
        /// @brief How many of the first ones are the same in both: later ones are others,
        /// whatever their numbers. Edges may come from another driver.
        std::uint32_t instances = none, pins = none, nets = none, vertices = none, edges = none, checks = none;
        /// @brief Of those, the edges from another vertex, the vertices with other edges
        /// out, the pins on another net, and the nets with other pins. Maybe repeated.
        std::vector<EdgeId> other_edges;
        std::vector<VertexId> drivers;
        std::vector<netlist::Index> moved_pins, other_nets;
        /// @brief Of those, what only one of the graphs has, as it is deleted in the other: in order,
        /// each once. What is kept for them may differ where all else is the same.
        std::vector<netlist::Index> gone_instances;
        std::vector<VertexId> gone_vertices;
        std::vector<EdgeId> gone_edges;

        /// @brief Whether they may differ at all.
        bool any() const { return vertices != none; }
        /// @brief These, and then `more`.
        void add(const GraphChanges &more);
        /// @brief Whether the values kept for two graphs' vertices, edges, ... are the
        /// same for the first `kept` ones, which both have, but for those of `gone`.
        template <typename T>
        static bool same(const std::vector<T> &a, const std::vector<T> &b, std::uint32_t kept, std::span<const std::uint32_t> gone = {})
        {
            const std::size_t count = std::min<std::size_t>(kept, a.size());
            if (count != std::min<std::size_t>(kept, b.size()))
                return false;
            const auto end = a.begin() + static_cast<std::ptrdiff_t>(count);
            for (auto x = a.begin(), y = b.begin();; ++x, ++y)
            {
                std::tie(x, y) = std::mismatch(x, end, y);
                if (x == end)
                    return true;
                if (!std::ranges::binary_search(gone, static_cast<std::uint32_t>(x - a.begin())))
                    return false;
            }
        }
    };
    /// @brief That; nothing when anything may differ.
    std::optional<GraphChanges> difference(const TimingGraph &a, const TimingGraph &b);
    /// @brief Room in `values` for `size` of them and some more, so that refit() seldom has
    /// to move them all. What they were is lost when there wasn't enough.
    template <typename T>
    void make_room(std::vector<T> &values, std::size_t size, util::Executor *executor = nullptr)
    {
        if (values.capacity() >= size)
            return;
        values = {};
        values.reserve(size + size / 16 + 64);
        // The system gives new memory out a page at a time, when it is first
        // written, which takes longer than the writing.
        if (executor && size * sizeof(T) >= util::big_memory)
            util::touch(values.data(), size * sizeof(T), *executor);
    }
    /// @brief Makes `values` one of `value` for each of a graph's vertices, edges, ...,
    /// with make_room() for them.
    template <typename T>
    void fill(std::vector<T> &values, std::size_t size, const T &value = {}, util::Executor *executor = nullptr)
    {
        make_room(values, size, executor);
        values.assign(size, value);
    }
    /// @brief Makes the values kept for each of a graph's vertices, edges, ... those for
    /// another graph's `size`, of which the first `kept` are the same: `fresh` for the rest.
    template <typename T>
    void refit(std::vector<T> &values, std::uint32_t kept, std::size_t size, const T &fresh = {})
    {
        if (kept < values.size())
            values.resize(kept);
        values.resize(size, fresh);
    }

    /// @brief A net edge between two voltages (plan §5.11.4): where the load's rails are in the driver's
    /// swing. A voltage that is the fraction x of the load's swing is `offset + ratio * x` of the driver's.
    struct NetCrossing
    {
        EdgeId edge = none;
        double offset = 0, ratio = 1;
        /// @brief Whether a voltage exception names a cell at either end: that the driver never takes
        /// the load past its threshold isn't an error then.
        bool excepted = false;
        bool operator==(const NetCrossing &) const = default;
        double of(double fraction) const { return offset + ratio * fraction; }
    };

    /// @brief One corner's binding (plan §5.3): each leaf's cell in the
    /// corner's libraries, and each cell edge's and check's arc in it
    /// (-1: disabled in this corner).
    struct CornerBinding
    {
        /// @brief The cells the leaves have, whatever the corner's libraries.
        std::shared_ptr<const netlist::LeafCells> leaves;
        std::vector<const le::liberty::CompiledCell *> cells;
        /// @brief The library each leaf's cell came from (null for none).
        std::vector<const le::liberty::CompiledLibrary *> libraries;
        // Shared by the bindings rebind() makes, which seldom differ in them.
        std::shared_ptr<const std::vector<int>> edge_arcs;
        std::shared_ptr<const std::vector<int>> check_arcs;
        /// @brief Of `cells`, those that are no library's; null for none. Their library is the one below.
        std::shared_ptr<const delaycalc::InterpolatedCells> interpolated;
        /// @brief The net edges between two voltages, by edge; null for none.
        std::shared_ptr<const std::vector<NetCrossing>> crossings;
        /// @brief The leaves that a voltage exception gives a library for other voltages than their supplies', ascending; null for none.
        std::shared_ptr<const std::vector<netlist::Index>> other_voltage;

        int edge_arc(EdgeId edge) const { return (*edge_arcs)[edge]; }
        int check_arc(std::uint32_t check) const { return (*check_arcs)[check]; }
        bool enabled(EdgeId edge) const { return edge_arc(edge) >= 0; }
        /// @brief Null for an edge whose ends have the same voltages, or where they aren't known.
        const NetCrossing *crossing(EdgeId edge) const
        {
            if (!crossings)
                return nullptr;
            const auto at = std::ranges::lower_bound(*crossings, edge, {}, &NetCrossing::edge);
            return at != crossings->end() && at->edge == edge ? &*at : nullptr;
        }
        /// @brief A leaf's cell as its library has it: of an interpolated one, the cell below.
        const le::liberty::CompiledCell *library_cell(netlist::Index leaf) const;
    };

    /// @brief Binds the leaves' cells in every corner. `corners[c]` is corner c's
    /// link libraries in order; an empty list means the cells themselves. Arcs match
    /// the cells' own by (from pin, to pin, timing_type, when, and for delay arcs
    /// timing_sense); a cell missing from a corner (STA-GRF-003) or an arc
    /// missing from its cell (STA-GRF-004) disables the edges there, reported once per cell.
    std::vector<CornerBinding> bind_corners(const TimingGraph &graph, std::shared_ptr<const netlist::LeafCells> leaves,
                                            const std::vector<std::vector<const le::liberty::CompiledLibrary *>> &corners,
                                            util::MessageLog *messages = nullptr);

    /// @brief `previous`, a binding in the same `libraries` of a graph that differs
    /// from `graph` by `changes`, with the cells of `leaves`: equal to bind_corners(),
    /// but only other leaves and those whose cell differs are bound again and reported.
    CornerBinding rebind(const CornerBinding &previous, const TimingGraph &graph, std::shared_ptr<const netlist::LeafCells> leaves,
                         const std::vector<const le::liberty::CompiledLibrary *> &libraries, util::MessageLog *messages = nullptr,
                         const GraphChanges &changes = {});
    /// @brief A leaf's cell and the library it is from.
    struct BoundCell
    {
        const le::liberty::CompiledCell *cell = nullptr;
        const le::liberty::CompiledLibrary *library = nullptr;
        bool operator==(const BoundCell &) const = default;
    };
    /// @brief `corner` with other cells: `cells` has each leaf's, null for the corner's own.
    /// Reports what those lack, as bind_corners() does.
    CornerBinding with_cells(const CornerBinding &corner, const TimingGraph &graph, std::span<const BoundCell> cells, util::MessageLog *messages = nullptr);
    /// @brief The leaves whose cell or library differs between two bindings, in order,
    /// of those the same in both graphs; empty (nullopt) when an arc of theirs is
    /// disabled in only one of them.
    std::optional<std::vector<netlist::Index>> rebound_leaves(const CornerBinding &a, const CornerBinding &b, const GraphChanges &changes = {});

    /// @brief Whether a timing type is a check (kept in checks(), not edges).
    bool is_check(le::LibertyTimingType type);
    /// @brief Whether an arc of this type is a delay edge of the graph.
    bool is_delay(le::LibertyTimingType type);
}
