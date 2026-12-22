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
#include "util/error.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace sta::search
{
    using TagId = std::uint32_t;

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
    };

    /// @brief One tag's arrivals at a vertex: [early/late][transition here],
    /// NaN where there is none.
    struct Arrival
    {
        TagId tag = 0;
        double v[2][2];
    };

    struct ArrivalOptions
    {
        /// @brief Also start, with no clock and at time 0, from inputs without
        /// an input delay and from black boxes' outputs
        /// (timing_report_unconstrained).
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

        static Tag tag(TagId id);
        static TagId id(const Tag &tag);

        /// @brief How many vertices have an arrival.
        std::size_t reached() const { return reached_; }

    private:
        friend class DataBuilder;
        std::shared_ptr<const ClockArrivals> clocks_;
        std::vector<std::size_t> first_;
        std::vector<std::uint32_t> count_;
        std::vector<Arrival> arrivals_;
        std::size_t reached_ = 0;
    };
}
