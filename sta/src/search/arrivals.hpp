#pragma once
// Data arrivals of one scenario (plan §5.8.1, §5.8.3, STA-061): from input
// ports with input delays, registers' clock pins and clocks used as data,
// through nets and combinational cells, early and late. Each arrival is
// tagged with the clock edge that launched it and is the time after that
// edge: add Clock::waveform for an absolute time, as for ClockArrivals.
//
// Data that gets to a latch while it is open goes on through it (plan §5.8.6,
// STA-064): it starts again at the latch, launched by the edge that opens it, but
// as late as it came.
//
// With statistical timing (ClockArrivals::sigmas()) an arrival has a Spread
// too, the sum of its way's from the clock's source on. Where ways meet, the
// worst time and the worst() spread are kept, which may be different ways':
// a bound no way is worse than. Slacks and paths follow single ways.
//
// Computed level by level in parallel, the same for any thread count.
// Immutable once run: share it.

#include "search/clock_arrivals.hpp"
#include "search/clock_groups.hpp"
#include "search/exceptions.hpp"
#include "search/latches.hpp"
#include "search/relations.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sta::search
{
    using TagId = std::uint64_t;
    inline constexpr TagId no_tag = ~TagId{0};

    /// @brief What an arrival comes from. Arrivals with the same tag merge.
    struct Tag
    {
        /// @brief The launching clock (an index into ClockNetwork::clocks());
        /// -1 for none: an input delay without a clock, an unconstrained input.
        int clock = -1;
        /// @brief The clock's own edge (rise 0, fall 1).
        int edge = 0;
        /// @brief The clock itself, used as data; else data it launched.
        bool clock_as_data = false;
        /// @brief Without the launching clock's latency, for paths that may get a
        /// set_max_delay or set_min_delay -ignore_clock_latency; the same paths
        /// have an arrival with it too.
        bool no_latency = false;
        /// @brief What the paths have matched of the mode's exceptions
        /// (Arrivals::state()); 0 for nothing.
        std::uint32_t state = 0;
    };

    /// @brief One tag's arrivals at a vertex: [early/late][transition here],
    /// NaN where there is none.
    struct Arrival
    {
        TagId tag = 0;
        double v[2][2];
    };

    /// @brief One way to an arrival at a vertex: `before + delay` (plus the
    /// vertex's ideal_latency()) is a value merged into it.
    struct Fanin
    {
        enum class Kind : std::uint8_t
        {
            start,  ///< an input delay, or an unconstrained start: it starts here
            data,   ///< the arrival at `from`, through `edge`
            launch, ///< a clock at a register's or latch's clock pin `from`
            clock,  ///< a clock leaving its network at `from`: data from here on
            source, ///< a clock that is data from its source, here, on
            /// Data that got to a latch while it was open. `edge` is the latch's data
            /// to output arc, `from` its enable pin: the tag is that of a launch there.
            borrow,
        };
        Kind kind = Kind::data;
        TagId tag = 0;
        /// @brief The arrival's at `from` (data).
        TagId from_tag = 0;
        int mm = 0;
        /// @brief The transition here, and at `from`.
        int rf = 0;
        int from_rf = 0;
        graph::EdgeId edge = graph::none;
        graph::VertexId from = graph::none;
        /// @brief The clock's point at `from` (launch, clock) or here (source).
        int point = -1;
        double before = 0;
        double delay = 0;
        /// @brief How they vary: nothing when timing isn't statistical, and for the
        /// `before` of a borrow, which has the deviations asked for in it.
        Spread before_spread;
        Spread spread;
        /// @brief borrow: the data's transition at the latch's data pin.
        int data_rf = 0;
        /// @brief Of an input delay's `before`: the latency it is relative to
        /// and the delay itself. The rest is the port's drive. borrow: when the
        /// clock opens the latch at the earliest, and how much later the data came.
        double reference = 0;
        double external = 0;
    };

    struct ArrivalOptions
    {
        /// @brief Also start, with no clock and at time 0, from inputs without
        /// an input delay and from black boxes' outputs
        /// (time_unconstrained_data). Always done with a set_max_delay or
        /// set_min_delay, which need no clock.
        bool unconstrained = false;
        /// @brief clock_lcm_limit.
        int edge_limit = 1000;
        /// @brief latch_max_iterations: passes around loops of latches before the
        /// data still getting later there counts as coming when they close.
        int latch_passes = 10;
        /// @brief Paths go on whether or not an exception makes them false, for
        /// Slacks::exception_uses().
        bool every_exception = false;

        bool operator==(const ArrivalOptions &) const = default;
    };

    /// @brief What an update changed, for what is worked out from the arrivals.
    struct ArrivalChanges
    {
        /// @brief Everything may have, the tags and their places too.
        bool full = false;
        /// @brief The vertices some of whose arrivals changed.
        std::vector<graph::VertexId> vertices;
        /// @brief Of those, the ones with arrivals of other tags or in another place.
        std::vector<graph::VertexId> other_tags;
        /// @brief The vertices whose ideal_latency() changed.
        std::vector<graph::VertexId> ideal;
        /// @brief How many vertices were worked out.
        std::size_t worked_out = 0;
    };

    /// @brief A launching clock edge against a latch's opening and closing ones.
    struct LatchPair
    {
        /// @brief Not between clocks set_clock_groups keeps apart.
        bool timed = true;
        LatchRelation relation;
        /// @brief Exceptions::between() the launching and the closing edge.
        std::vector<std::uint32_t> exceptions;
    };

    class Arrivals
    {
    public:
        /// @brief `root` is read while it runs (the constraint objects); nothing
        /// is kept from it. An input delay that names a clock that doesn't
        /// exist (STA-SRC-014) or a reference pin its clock doesn't reach
        /// (STA-SRC-015) is an error.
        static Result<std::shared_ptr<const Arrivals>> run(const le::Root &root, std::shared_ptr<const ClockArrivals> clocks,
                                                           const ArrivalOptions &options, util::Executor *executor, util::MessageLog *messages);

        /// @brief run(), from the `previous` result, of delays and clock arrivals
        /// that changed since as given. Works everything out again when the
        /// exceptions, clocks or starts are others, when paths match exceptions in a
        /// way none did before, when a change
        /// gets to a latch that passes data on, or when more than `full_above`
        /// vertices would be worked out. Uses up `previous` when nobody else
        /// holds it.
        static Result<std::shared_ptr<const Arrivals>> update(const le::Root &root, std::shared_ptr<const Arrivals> previous, std::shared_ptr<const ClockArrivals> clocks,
                                                              const ArrivalOptions &options, const delaycalc::DelayChanges &delays, const ClockChanges &clock_changes,
                                                              std::size_t full_above, util::Executor *executor, util::MessageLog *messages, ArrivalChanges &changes);
        /// @brief Lets go of the clock arrivals when nobody else holds `result`, so
        /// that they can be updated in place; it is then only good for update().
        static void release(const std::shared_ptr<const Arrivals> &result);

        const ArrivalOptions &options() const { return options_; }
        const ClockArrivals &clocks() const { return *clocks_; }
        const std::shared_ptr<const ClockArrivals> &clocks_ptr() const { return clocks_; }
        const graph::TimingGraph &graph() const { return clocks_->network().graph(); }

        /// @brief A vertex's arrivals, by tag.
        std::span<const Arrival> at(graph::VertexId v) const { return std::span(arrivals_).subspan(first_[v], count_[v]); }
        /// @brief A vertex's arrival with a tag, or null.
        const Arrival *find(graph::VertexId v, TagId tag) const;

        /// @brief How one of at()'s or find()'s arrivals varies: the worst() of the
        /// ways to it; nothing when timing isn't statistical.
        Spread spread(const Arrival &a, int mm, int rf) const
        {
            if (variances_.empty())
                return {};
            const auto place = static_cast<std::size_t>(&a - arrivals_.data());
            return {variances_[place].v[mm][rf], thirds_.empty() ? 0 : thirds_[place].v[mm][rf]};
        }

        /// @brief Where at(v) starts in the list of every arrival, for values
        /// kept beside them; and the length of that list, which may have unused places.
        std::size_t first(graph::VertexId v) const { return first_[v]; }
        std::size_t size() const { return arrivals_.size(); }

        /// @brief Whether a clock (with a waveform) is defined at a vertex: it
        /// alone says when the pin switches, so data arriving there (a
        /// divider's own output) goes no further.
        bool defines_clock(graph::VertexId v) const;
        /// @brief What set_ideal_latency added to a vertex's arrivals, or null.
        const Cases *ideal_latency(graph::VertexId v) const
        {
            const auto it = ideal_latency_.find(v);
            return it == ideal_latency_.end() ? nullptr : &it->second;
        }

        /// @brief The enables a latch's data pin is checked against; empty for
        /// any other pin, and for a latch that a constant holds open.
        std::span<const LatchEnable> latch_enables(graph::VertexId data) const
        {
            const auto it = latch_data_.find(data);
            return it == latch_data_.end() ? std::span<const LatchEnable>() : it->second;
        }
        /// @brief For a tag with a clock that arrives at a latch's data pin.
        const LatchPair &latch_pair(const Tag &launch, int clock, int opens, int closes) const { return latch_pairs_.at(pair_key(launch, clock, opens, closes)); }

        /// @brief Every way to the arrivals at a vertex, in a fixed order: the
        /// arrivals are the worst of them, where at(v) has them (set_sense and
        /// constants take some away). `mm`, `rf`: only early or late arrivals, of one
        /// transition at `v` (-1: both).
        void for_each_fanin(graph::VertexId v, const std::function<void(const Fanin &)> &fn, int mm = -1, int rf = -1) const;

        const Exceptions &exceptions() const { return *exceptions_; }
        const PathState &state(TagId id) const { return states_[tag(id).state]; }
        /// @brief The tag of the arrivals with tag `id` once they are at `v` as
        /// `rf`; no_tag when none gets there.
        TagId next(TagId id, graph::VertexId v, int rf) const;

        static Tag tag(TagId id);
        static TagId id(const Tag &tag);

        /// @brief How many vertices have an arrival.
        std::size_t reached() const { return reached_; }

    private:
        friend class DataBuilder;
        // `intern(state)` gives a state's number, or none for one unknown.
        template <typename Intern, typename Fn>
        void each_fanin(graph::VertexId v, Intern intern, Fn fn, int only_mm = -1, int only_rf = -1) const;
        // Calls give(fanin, before without the clock's latency, the borrowed part of
        // that) for what gets to `v` through latches while they are open.
        template <typename Give>
        void each_borrow(graph::VertexId v, std::span<const int> rfs, Give give) const;
        std::uint32_t find_state(const PathState &state) const;

        std::shared_ptr<const ClockArrivals> clocks_;
        // What it was made from, for update().
        std::shared_ptr<const ClockNetwork> network_;
        ArrivalOptions options_;
        ClocksApart apart_;
        // set_sense -type data -stop_propagation at a vertex.
        struct Stop
        {
            graph::VertexId vertex;
            std::vector<std::string> clocks; // empty: every clock
            bool used = false;
        };
        std::vector<Stop> stops_;
        // By vertex: a latch that passes data on, or somewhere its data gets to.
        // Empty with no such latch.
        std::vector<std::uint8_t> through_latch_;
        std::vector<std::size_t> first_;
        std::vector<std::uint32_t> count_;
        std::vector<Arrival> arrivals_;
        struct Variances
        {
            double v[2][2]; // [early/late][transition], 0 where the arrival has none
        };
        // Of arrivals_, and their third moments; empty when timing isn't statistical, and the
        // second unless ClockArrivals::skewed().
        std::vector<Variances> variances_, thirds_;
        std::unordered_map<graph::VertexId, Cases> ideal_latency_;
        // Arrivals that start at a vertex, and Fanin's parts of each.
        struct Start
        {
            TagId tag;
            double v[2][2], reference[2][2], external[2][2];
            // The worst without the reference, and its delay.
            double bare[2][2], bare_external[2][2];
            // The worst() spread, of v and of bare.
            Spread spread[2][2] = {}, bare_spread[2][2] = {};
        };
        std::shared_ptr<const Exceptions> exceptions_;
        // Every state some arrival had, in order, so that arrivals are in the same
        // order whatever they were worked out from; [0] is empty.
        std::vector<PathState> states_{PathState{}};
        std::map<PathState, std::uint32_t> state_numbers_{{PathState{}, 0u}};
        std::unordered_map<graph::VertexId, std::vector<Start>> starts_;
        std::size_t reached_ = 0;
        // Places in arrivals_ no vertex uses any more, since an update.
        std::size_t unused_ = 0;

        // A latch's data to output arc that isn't disabled, and an enable of it.
        struct LatchArc
        {
            graph::EdgeId edge;
            LatchEnable enable;
        };
        static std::uint64_t pair_key(const Tag &launch, int clock, int opens, int closes)
        {
            return ((static_cast<std::uint64_t>(launch.clock) << 32 | static_cast<std::uint32_t>(clock)) << 3) |
                   static_cast<std::uint64_t>(4 * launch.edge + 2 * opens + closes);
        }
        // By output, and by data pin.
        std::unordered_map<graph::VertexId, std::vector<LatchArc>> latch_outputs_;
        std::unordered_map<graph::VertexId, std::vector<LatchEnable>> latch_data_;
        std::unordered_map<std::uint64_t, LatchPair> latch_pairs_;
        // Outputs in loops of latches that didn't settle: data that gets there
        // while the latch is open counts as coming when it closes.
        std::unordered_set<graph::VertexId> latch_unsettled_;
        // While the arrivals are worked out: before anything is known at the
        // latches, and until every tag that may go through them has a place.
        enum class Borrowing : std::uint8_t
        {
            tags,   // each comes at -infinity
            values, // the same, and what really comes
            done,
        };
        Borrowing borrowing_ = Borrowing::tags;
    };

    /// @brief "the input delay on in1, in2", for messages.
    std::string io_delay_name(const le::StaIoDelayData &delay);
    /// @brief The clock an input or output delay is relative to; -1 for none.
    /// Errors: STA-SRC-014 (no such clock), -015 (a reference pin but no clock).
    Result<int> io_clock(const ClockNetwork &network, const le::StaIoDelayData &delay);
    /// @brief What an input or output delay is relative to besides its clock's
    /// edge: the clock's latency, or its arrival at the reference pin
    /// (STA-SRC-015 when it doesn't get there). With the worst() spread.
    struct IoReference
    {
        double time = 0;
        Spread spread;
    };
    Result<IoReference> io_reference(const ClockArrivals &clocks, const le::StaIoDelayData &delay, int clock, int mm);
}
