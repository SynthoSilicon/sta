#pragma once
// Data arrivals of one scenario (plan §5.8.1, §5.8.3, STA-061): from input
// ports with input delays, registers' clock pins and clocks used as data,
// through nets and combinational cells, early and late. Each arrival is
// tagged with the clock edge that launched it and is the time after that
// edge: add Clock::waveform for an absolute time, as for ClockArrivals.
//
// Computed level by level in parallel, the same for any thread count.
// Immutable once run: share it.

#include "search/clock_arrivals.hpp"
#include "search/exceptions.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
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
        /// @brief Of an input delay's `before`: the latency it is relative to
        /// and the delay itself. The rest is the port's drive.
        double reference = 0;
        double external = 0;
    };

    struct ArrivalOptions
    {
        /// @brief Also start, with no clock and at time 0, from inputs without
        /// an input delay and from black boxes' outputs
        /// (timing_report_unconstrained). Always done with a set_max_delay or
        /// set_min_delay, which need no clock.
        bool unconstrained = false;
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

        const ClockArrivals &clocks() const { return *clocks_; }
        const std::shared_ptr<const ClockArrivals> &clocks_ptr() const { return clocks_; }
        const graph::TimingGraph &graph() const { return clocks_->network().graph(); }

        /// @brief A vertex's arrivals, by tag.
        std::span<const Arrival> at(graph::VertexId v) const { return std::span(arrivals_).subspan(first_[v], count_[v]); }
        /// @brief A vertex's arrival with a tag, or null.
        const Arrival *find(graph::VertexId v, TagId tag) const;

        /// @brief Where at(v) starts in the list of every arrival, for values
        /// kept beside them; and the length of that list.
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
        std::uint32_t find_state(const PathState &state) const;

        std::shared_ptr<const ClockArrivals> clocks_;
        std::vector<std::size_t> first_;
        std::vector<std::uint32_t> count_;
        std::vector<Arrival> arrivals_;
        std::unordered_map<graph::VertexId, Cases> ideal_latency_;
        // Arrivals that start at a vertex, and Fanin's parts of each.
        struct Start
        {
            TagId tag;
            double v[2][2], reference[2][2], external[2][2];
            // The worst without the reference, and its delay.
            double bare[2][2], bare_external[2][2];
        };
        std::shared_ptr<const Exceptions> exceptions_;
        // Every state some arrival had; [0] is empty.
        std::vector<PathState> states_{PathState{}};
        std::map<PathState, std::uint32_t> state_numbers_{{PathState{}, 0u}};
        std::unordered_map<graph::VertexId, std::vector<Start>> starts_;
        std::size_t reached_ = 0;
    };

    /// @brief "the input delay on in1, in2", for messages.
    std::string io_delay_name(const le::StaIoDelayData &delay);
    /// @brief The clock an input or output delay is relative to; -1 for none.
    /// Errors: STA-SRC-014 (no such clock), -015 (a reference pin but no clock).
    Result<int> io_clock(const ClockNetwork &network, const le::StaIoDelayData &delay);
    /// @brief What an input or output delay is relative to besides its clock's
    /// edge: the clock's latency, or its arrival at the reference pin
    /// (STA-SRC-015 when it doesn't get there).
    Result<double> io_reference(const ClockArrivals &clocks, const le::StaIoDelayData &delay, int clock, int mm);
}
