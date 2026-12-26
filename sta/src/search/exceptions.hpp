#pragma once
// A mode's timing exceptions and path groups, applied to paths (plan §5.8.5,
// STA-063): set_false_path, set_multicycle_path, set_max_delay, set_min_delay
// and group_path.
//
// Whether a path matches is only known at its end, but arrivals merge on the
// way there. So an arrival's tag carries a state: which exceptions its paths
// have matched the -from of, and how many of their -through sets they have met.
// Arrivals with different states don't merge. What depends on clocks or the
// endpoint alone needs no state: it is looked up at the endpoint.
//
// Immutable once built: share it.

#include "search/clock_network.hpp"
#include "search/relations.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace sta::search
{
    /// @brief One exception, resolved.
    struct Exception
    {
        le::StaExceptionId id;
        le::StaExceptionKind kind{};
        /// @brief For early (hold) and late (setup) paths.
        bool on[2] = {true, true};
        /// @brief -rise, -fall: the data's transition at the endpoint, a bit each.
        std::uint8_t rf = 3;
        /// @brief Of those of one kind that match a path, the highest wins.
        int rank = 0;

        int multiplier = 0;
        bool start = false, end = false;
        double value = 0;
        bool ignore_clock_latency = false;
        /// @brief group_path: Slacks' number of the group.
        int group = -1;

        /// @brief The launching and capturing clock edges it names: (clock, edges).
        using ClockEdges = std::vector<std::pair<int, std::uint8_t>>;
        bool has_from = false, has_to = false;
        /// @brief -from and -to name pins, ports or cells.
        bool from_pins = false, to_pins = false;
        ClockEdges from_clocks, to_clocks;
        /// @brief How many -through sets it has.
        std::uint32_t throughs = 0;

        bool operator==(const Exception &) const = default;
    };

    /// @brief Which exceptions the paths of an arrival are matching: (exception,
    /// -through sets met), sorted. One with no -from pins isn't listed before
    /// it meets its first set.
    using PathState = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

    /// @brief What applies to paths with one state between two clock edges.
    struct Effect
    {
        /// @brief False: a false path.
        bool timed = true;
        /// @brief The set_max_delay or set_min_delay instead of the clocks' relation.
        const Exception *delay = nullptr;
        Multicycle multicycle;
        /// @brief The group_path's group; -1 for none.
        int group = -1;
    };

    /// @brief The exceptions that match paths with one state between two clock edges, and
    /// of those the ones whose Effect it is; numbers in Exceptions::all(), maybe repeated.
    struct Matches
    {
        std::vector<std::uint32_t> all, deciding;
    };

    class Exceptions
    {
    public:
        /// @brief `starts`: vertices where an input delay starts paths. `root` is
        /// only read while it runs. `every`: false paths go on to their end like others, and
        /// equal ones stay apart, to tell which exceptions match paths (Matches).
        static std::shared_ptr<const Exceptions> build(const le::Root &root, const ClockNetwork &network,
                                                       const std::function<bool(graph::VertexId)> &starts, bool every = false);

        /// @brief Whether they are the same, of what the graphs have in common where
        /// they differ by `changes`.
        bool same_as(const Exceptions &other, const graph::GraphChanges &changes) const;

        bool empty() const { return all_.empty(); }
        const std::vector<Exception> &all() const { return all_; }
        /// @brief A set_max_delay (late) or set_min_delay (early): they also time
        /// paths without a clock.
        bool has_delays(int mm) const { return has_delays_[mm]; }
        bool has_delays() const { return has_delays_[0] || has_delays_[1]; }
        /// @brief group_path's groups, but for those named like a clock:
        /// numbered from the clocks' count + 3.
        const std::vector<std::string> &groups() const { return groups_; }

        /// @brief What makes slack impossible to give; empty for none.
        const std::string &unsupported() const { return unsupported_; }
        /// @brief Objects no path starts or ends at, each with its command.
        const std::vector<std::string> &ignored() const { return ignored_; }
        /// @brief Exceptions some of whose objects are no longer in the design.
        const std::vector<std::string> &unresolved() const { return unresolved_; }

        // Paths on their way.

        /// @brief The state of paths launched by a clock edge (clock -1: none)
        /// from `v`, as `rf` there. `source`: the clock's own source, for a
        /// clock used as data that left its network at `v`; else none.
        PathState start(int clock, int edge, graph::VertexId v, int rf, graph::VertexId source, int source_rf) const;
        /// @brief Whether -from names `v`, a register's or latch's output.
        bool launches_at(graph::VertexId v) const { return !flags_.empty() && (flags_[v] & output_flag); }
        /// @brief `state` of paths launched from a clock pin, start()'s, once they
        /// leave through the register's or latch's output `v` as `rf`: those
        /// a -from naming the output is about.
        void launch(PathState &state, graph::VertexId v, int rf) const;
        /// @brief Whether advance() changes anything at `v`.
        bool passes(graph::VertexId v) const { return !flags_.empty() && (flags_[v] & through_flag); }
        /// @brief `state` once its paths pass `v` as `rf`.
        void advance(PathState &state, int clock, int edge, graph::VertexId v, int rf) const;
        /// @brief Whether every path with this state is false, wherever it ends.
        bool all_false(const PathState &state, int mm) const;
        /// @brief Whether one of these paths may get a -ignore_clock_latency
        /// set_max_delay (late) or set_min_delay (early).
        bool may_ignore_latency(const PathState &state, int clock, int edge, int mm) const;
        /// @brief Whether -from names a vertex.
        bool starts_at(graph::VertexId v) const { return !flags_.empty() && (flags_[v] & from_flag); }

        // Paths at their end.

        /// @brief The exceptions without pins in -from or -through that match
        /// these clock edges, whatever the endpoint; by index.
        std::vector<std::uint32_t> between(int from, int from_edge, int to, int to_edge) const;
        /// @brief What applies to a path that ends at `v` as `rf`; `between` is
        /// between()'s for the same edges.
        Effect effect(const PathState &state, std::span<const std::uint32_t> between, int from, int from_edge, int to, int to_edge, graph::VertexId v, int rf,
                      int mm, Matches *matches = nullptr) const;

    private:
        friend class ExceptionBuilder;
        static constexpr std::uint8_t from_flag = 1, through_flag = 2, to_flag = 4, output_flag = 8;
        // An exception naming a vertex, at the transitions `mask`; `index`: which -through.
        struct Hit
        {
            std::uint32_t exception;
            std::uint32_t index;
            std::uint8_t mask;
            bool operator==(const Hit &) const = default;
        };
        using Hits = std::unordered_map<graph::VertexId, std::vector<Hit>>;

        static bool has(const Exception::ClockEdges &set, int clock, int edge);
        // -from is met by the launching clock edge alone, or there is none.
        static bool from_any_pin(const Exception &e, int clock, int edge) { return !e.has_from || has(e.from_clocks, clock, edge); }
        bool complete(std::pair<std::uint32_t, std::uint32_t> entry) const { return entry.second == all_[entry.first].throughs; }
        void tidy(PathState &state) const;

        std::vector<Exception> all_;
        std::vector<std::string> groups_;
        std::string unsupported_;
        std::vector<std::string> ignored_, unresolved_;
        bool has_delays_[2] = {false, false};
        // By vertex: which of the lists below name it. Empty with no exceptions.
        std::vector<std::uint8_t> flags_;
        // outputs_: -from naming registers' and latches' outputs themselves.
        Hits from_, outputs_, through_, to_;
        // -from with both pins and clocks; -ignore_clock_latency.
        std::vector<std::uint32_t> mixed_from_, ignore_latency_;
        // False paths that differ only in what is behind a path once it has
        // met all their -through sets: the first of them.
        std::vector<std::uint32_t> same_false_;
        bool every_ = false;
    };
}
