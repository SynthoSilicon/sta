#pragma once
// Clock reconvergence pessimism removal (plan §5.8.8, STA-066): how much of the
// difference between a launching and a capturing clock's arrivals isn't real,
// because the pins both ways share were counted late for one and early for
// the other.
//
// A clock's way to a pin is the worst one, early or late, through its
// network, and for a generated clock before that through its master's. The credit
// is the late arrival less the early one at the last pin the two ways share.
// With statistical timing the same goes for the ways' variances up to there:
// what the shared cells vary by moves both clocks alike.
//
// Immutable once built: share it.

#include "search/clock_arrivals.hpp"
#include "util/parallel.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace sta::search
{
    class Crpr
    {
    public:
        /// @brief `any_transition`: shared_clock_credit_edges either. Null when no clock gets
        /// anywhere earlier than it may be late, so that no path has a credit, unless
        /// `for_ways`: only way() is wanted then.
        static std::shared_ptr<Crpr> build(std::shared_ptr<const ClockArrivals> clocks, bool any_transition, util::Executor *executor, bool for_ways = false);

        /// @brief Reads the arrivals from `clocks` from now on, which have the same
        /// ways and values; null to let go of them.
        void rebind(std::shared_ptr<const ClockArrivals> clocks) { clocks_ = std::move(clocks); }

        /// @brief A clock's arrival at one of its points.
        struct Pin
        {
            int clock = -1;
            int point = -1;
            /// @brief The clock's own edge, and the transition at the point.
            int edge = 0;
            int rf = 0;
        };
        /// @brief One pin of a way.
        struct Place
        {
            graph::VertexId vertex;
            /// @brief Whose network it is in, and its point there; -1 past a
            /// register on the way to a generated clock.
            int clock;
            int point;
            int edge;
            int rf;
            double arrival;
            /// @brief The crosstalk in `arrival`, with its derate.
            double noise;
            double variance;

            bool same(const Place &o) const { return vertex == o.vertex && clock == o.clock && (point < 0) == (o.point < 0); }
        };
        struct Way
        {
            /// @brief From the pin back to the first clock's source.
            std::vector<Place> places;
            /// @brief The part of that source's latency that differs from one
            /// cycle to the next (set_clock_latency -dynamic).
            double dynamic = 0;
            /// @brief An ideal clock's network latency at the pin, which its
            /// place leaves out: it counts for this pin alone.
            double latency = 0;
        };
        /// @brief Replaces `out` with the way of the early or late arrival at `pin`.
        void way(const Pin &pin, int mm, Way &out) const;

        /// @brief The credit of a late and an early way, never negative. `same_edge`:
        /// they are ways of the very same edge, not of two in different cycles, whose
        /// neighbours need not switch alike: the credit then leaves crosstalk out.
        double credit(const Way &late_way, const Way &early_way, bool same_edge) const;
        /// @brief How much of the two ways' variances is the shared part's, counted in
        /// each: up to the last pin the same transition of the same clock edge goes
        /// through in both. The cells there vary alike in every cycle.
        double shared_variance(const Way &late_way, const Way &early_way) const;

    private:
        static constexpr std::uint32_t none = ~std::uint32_t{0};
        static std::size_t slot(int point, int mm, int edge, int rf) { return static_cast<std::size_t>(point) * 8 + static_cast<std::size_t>(4 * mm + 2 * edge + rf); }
        double spread(const Place &p, bool noise) const;
        // The crosstalk at a point, where a way starts there.
        double source_noise(int clock, graph::VertexId v, int mm, int edge) const;
        double noise(int clock, int point, int mm, int edge, int rf) const { return noise_.empty() ? 0.0 : noise_[static_cast<std::size_t>(clock)][slot(point, mm, edge, rf)]; }

        std::shared_ptr<const ClockArrivals> clocks_;
        bool any_transition_ = false;
        // Per clock and slot(): 2 * the point before + the transition there.
        std::vector<std::vector<std::uint32_t>> before_;
        // Per clock and slot(source, ...) without rf: a generated clock's way from its
        // master to the pin before its own source, from there back.
        std::vector<std::vector<std::vector<Place>>> master_;
        // Per clock and slot(): the crosstalk in the arrival; empty without any. And
        // per clock and slot(source, ...) without rf: in its latency there.
        std::vector<std::vector<double>> noise_, source_noise_;
    };
}
