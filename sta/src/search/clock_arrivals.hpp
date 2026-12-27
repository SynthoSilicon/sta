#pragma once
// Clock arrivals of one scenario (plan §5.8.2, STA-060): when each clock's
// edges get to each pin of its network, early and late. An arrival is the
// time after the clock's own edge: source latency, plus the network's part
// (computed, derated delays where the clock is propagated, set_clock_latency at the
// clock pins of an ideal one). Add the edge's time (Clock::waveform) for an
// absolute time.
//
// With statistical timing (Derates::sigmas()) each arrival has a Spread too,
// the sum of its way's; the way kept where several meet is the one that comes
// last (or, early, first) at that many standard deviations.

#include "delaycalc/delay_calc.hpp"
#include "search/clock_network.hpp"
#include "search/derates.hpp"
#include "util/parallel.hpp"

#include <memory>
#include <vector>

namespace sta::search
{
    /// @brief [early/late][clock edge][transition here]; NaN where the edge
    /// doesn't arrive as that transition.
    struct ClockArrival
    {
        double v[2][2][2];
    };

    /// @brief What an update changed, for what is worked out from clock arrivals.
    struct ClockChanges
    {
        /// @brief Everything may have: another network, derates or graph.
        bool full = false;
        /// @brief The arrivals were worked out again. Even where none changed, the
        /// ways behind them may have.
        bool ways = false;
        /// @brief The vertices where some clock's arrival changed, each once.
        std::vector<graph::VertexId> vertices;
    };

    class ClockArrivals
    {
    public:
        static std::shared_ptr<const ClockArrivals> run(std::shared_ptr<const ClockNetwork> network,
                                                        std::shared_ptr<const delaycalc::DelayCalc> delays,
                                                        std::shared_ptr<const Derates> derates, util::Executor *executor);

        /// @brief run(), from the `previous` result, of delays that `changed` since.
        /// Only another delay on a clock's way makes it work the arrivals out again.
        /// `derates_followed`: where these derates differ from those of `previous`, the
        /// edges are in `changed`. Uses up `previous` when nobody else holds it.
        static std::shared_ptr<const ClockArrivals> update(std::shared_ptr<const ClockArrivals> previous, std::shared_ptr<const ClockNetwork> network,
                                                           std::shared_ptr<const delaycalc::DelayCalc> delays, std::shared_ptr<const Derates> derates,
                                                           const delaycalc::DelayChanges &changed, util::Executor *executor, ClockChanges &changes,
                                                           bool derates_followed = false);
        /// @brief Lets go of the delays when nobody else holds `result`, so that they
        /// can be updated in place; it is then only good for update().
        static void release(const std::shared_ptr<const ClockArrivals> &result);

        const ClockNetwork &network() const { return *network_; }
        const std::shared_ptr<const ClockNetwork> &network_ptr() const { return network_; }
        const std::shared_ptr<const delaycalc::DelayCalc> &delays_ptr() const { return delays_; }
        const Derates &derates() const { return *derates_; }
        const std::shared_ptr<const Derates> &derates_ptr() const { return derates_; }
        /// @brief An arc's derated delay on a clock's way, and on a data path.
        double clock_delay(graph::EdgeId e, int mm, int in, int out) const { return derates_->delay(*delays_, e, mm, in, out, PathUse::clock); }
        double data_delay(graph::EdgeId e, int mm, int in, int out) const { return derates_->delay(*delays_, e, mm, in, out, PathUse::data); }

        /// @brief How many standard deviations a path is taken at; 0: timing isn't statistical.
        double sigmas() const { return derates_->sigmas(); }
        /// @brief How clock_delay() and data_delay() vary.
        Spread clock_spread(graph::EdgeId e, int mm, int in, int out) const { return derates_->spread(*delays_, e, mm, in, out, PathUse::clock); }
        Spread data_spread(graph::EdgeId e, int mm, int in, int out) const { return derates_->spread(*delays_, e, mm, in, out, PathUse::data); }
        /// @brief Whether third moments count too.
        bool skewed() const { return sigmas() != 0 && delays_->options().moments; }

        /// @brief A clock's arrival at one of its points: at an ideal
        /// clock's sink it includes the network latency. NaN for a clock with no
        /// waveform.
        double arrival(int clock, int point, int mm, int edge, int rf) const;
        /// @brief The same without the ideal network latency: what goes on
        /// through the network (and into data paths that branch off it).
        double raw(int clock, int point, int mm, int edge, int rf) const { return raw_[clock][point].v[mm][edge][rf]; }
        /// @brief How raw() and arrival() vary; nothing when timing isn't statistical.
        Spread spread(int clock, int point, int mm, int edge, int rf) const
        {
            return variance_.empty() ? Spread{} : Spread{variance_[clock][point].v[mm][edge][rf], third_.empty() ? 0 : third_[clock][point].v[mm][edge][rf]};
        }
        /// @brief A clock's latency at one of its sources (0 for a virtual clock):
        /// set, or for a generated clock its master's arrival there.
        double source_latency(int clock, std::size_t source, int mm, int edge) const { return source_latency_[clock][source][mm][edge]; }
        Spread source_spread(int clock, std::size_t source, int mm, int edge) const { return variance_.empty() ? Spread{} : source_spread_[clock][source][mm][edge]; }

        /// @brief One pin on a clock's way through its network.
        struct Step
        {
            int point = -1;
            /// @brief The transition here.
            int rf = 0;
            /// @brief The edge it came through; none at the start.
            graph::EdgeId edge = graph::none;
        };
        /// @brief The way that gives raw(clock, point, mm, edge, rf): from one of
        /// the clock's sources (or the pin whose network latency starts
        /// again) to `point`. Empty when the edge doesn't arrive as `rf`.
        std::vector<Step> way(int clock, int point, int mm, int edge, int rf) const;
        /// @brief The step of that way before `point`, with the edge from it
        /// to `point`; point -1 where the way starts.
        Step before(int clock, int point, int mm, int edge, int rf) const;

        /// @brief One pin on the way to a generated clock's source, and when the
        /// clock gets there, in the frame of the generated clock's edge.
        struct SourceStep
        {
            graph::VertexId vertex = graph::none;
            int rf = 0;
            graph::EdgeId edge = graph::none;
            double arrival = 0;
            /// @brief The clock whose edge `clock_edge` this is, and its point here;
            /// point -1 past a register, off that clock's network.
            int clock = -1;
            int point = -1;
            int clock_edge = 0;
            /// @brief The ideal network latency that `arrival` gained here: an
            /// ideal master's, where it enters a register or a -source pin.
            double network_latency = 0;
            Spread spread; // of `arrival`
            /// @brief The edge's delay isn't in `arrival`: the network is ideal there.
            bool ideal = false;
        };
        struct SourceWay
        {
            /// @brief From the first master's source (masters may be generated
            /// too) to the generated clock's own source, the last step.
            std::vector<SourceStep> steps;
            /// @brief The first master's own source latency.
            double latency = 0;
        };
        /// @brief The way that gives a generated clock its source_latency();
        /// no steps when that was set, or for a clock that isn't generated.
        SourceWay source_way(int clock, std::size_t source, int mm, int edge) const;
        /// @brief Which of a clock's sources a vertex is; -1 for none.
        int source_index(int clock, graph::VertexId v) const;

    private:
        friend class ArrivalBuilder;
        std::shared_ptr<const ClockNetwork> network_;
        std::shared_ptr<const delaycalc::DelayCalc> delays_;
        std::shared_ptr<const Derates> derates_;
        std::vector<std::vector<ClockArrival>> raw_;
        std::vector<std::vector<Cases>> source_latency_;
        // Their spreads, laid out alike (anything where raw_ is NaN); empty when timing isn't
        // statistical, and third_ unless skewed().
        std::vector<std::vector<ClockArrival>> variance_, third_;
        std::vector<std::vector<Spreads>> source_spread_;
    };
}
