#pragma once
// Setup and hold slack of one scenario (plan §5.8.4, STA-062): Liberty setup,
// hold, recovery and removal checks and output delays against the scenario's
// arrivals, required times back through the design, and the worst slack of
// each endpoint by path group.
//
// Times are after the launching clock's edge, like Arrivals: a check's
// required time is the relation between the two clocks' edges (relations.hpp)
// plus the capturing clock's arrival, less (hold: plus) the library's or the
// output delay's value and the uncertainty. The mode's exceptions (exceptions.hpp)
// leave checks out, move the edges, or put a delay in the relation's place.
//
// With statistical timing a path's slack is taken ClockArrivals::sigmas()
// standard deviations below its mean. Its Spread is the sum of its own, the
// capturing clock's and the check's, less what both clocks share. Deviations don't
// add up along a path, so what is kept at a pin is a bound (the worst time and
// the worst() spread), and an endpoint's slack comes from single paths.
//
// Immutable once run: share it.

#include "graph/timing_graph.hpp"
#include "search/arrivals.hpp"
#include "search/crpr.hpp"
#include "search/relations.hpp"
#include "util/error.hpp"
#include "util/held_messages.hpp"

#include <le/extension.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sta::search
{
    enum class CheckKind : std::uint8_t
    {
        setup, ///< a register's or latch's data pin
        hold,
        recovery, ///< an asynchronous preset or clear pin
        removal,
        output, ///< an output delay: setup when late, hold when early
        data_setup, ///< data against other data: set_data_check, or a library's non-sequential check
        data_hold,
        nochange_setup, ///< a library's no-change check: data settles before the clock's pulse
        nochange_hold,  ///< and holds until after it
        unconstrained,  ///< nothing: the path ends where nothing is checked (PathQuery::unconstrained)
    };

    /// @brief One arrival against one check: every number a report shows.
    struct Check
    {
        CheckKind kind = CheckKind::setup;
        /// @brief late: the data's latest arrival (setup, recovery); early: its
        /// earliest (hold, removal).
        int mm = delaycalc::late;
        graph::VertexId endpoint = graph::none;
        TagId launch = 0;
        /// @brief The data's transition at the endpoint.
        int rf = 0;
        /// @brief The capturing clock, and which of its edges; -1 for none: only
        /// a set_max_delay or set_min_delay times the path.
        int clock = -1;
        int clock_edge = 0;
        /// @brief Its pin and the transition there; none for an output delay.
        graph::VertexId clock_vertex = graph::none;
        int clock_rf = 0;
        /// @brief Of data against other data: the other's pin and its transition there.
        /// `clock` launches that one, and `clock_arrival` is when it comes.
        graph::VertexId against = graph::none;
        int against_rf = 0;
        /// @brief The graph's check (TimingGraph::checks()); none for an output delay,
        /// a set_data_check or a ClockGate's setup and hold.
        std::uint32_t check = graph::none;
        /// @brief The path group (Slacks::group_name()).
        int group = 0;

        /// @brief The launch edge's time, and the capture edge's after it.
        double launch_edge = 0;
        double relation = 0;
        /// @brief The capturing clock's arrival after its edge.
        double clock_arrival = 0;
        double uncertainty = 0;
        /// @brief The library's setup or hold time with its derate, or the output delay.
        double value = 0;
        double derate = 1;
        double arrival = 0;
        double required = 0;
        /// @brief The clock reconvergence pessimism in `required` taken out again. It
        /// depends on the path: 0 but for one path's check (find_paths()).
        double credit = 0;
        /// @brief The launching and the capturing edge are one and the same.
        bool same_edge = false;
        /// @brief The set_max_delay or set_min_delay whose value `relation` is.
        std::optional<le::StaExceptionId> delay;
        /// @brief Its -ignore_clock_latency: neither clock's latency counts.
        bool no_latency = false;
        /// @brief Setup at a latch, whose capture edge is the one that closes it:
        /// when its clock opens it at the earliest, after the launch edge. NaN for
        /// any other check. Data that comes later borrows from the latch's next paths.
        double opens = std::numeric_limits<double>::quiet_NaN();
        /// @brief The set_max_time_borrow there (NaN: none), and by how much it makes
        /// `required` earlier.
        double borrow_limit = std::numeric_limits<double>::quiet_NaN();
        double limited = 0;
        /// @brief The most `credit` a path can get before that limit counts.
        double most_credit = std::numeric_limits<double>::infinity();

        /// @brief How many standard deviations the slack is taken below its mean; 0:
        /// timing isn't statistical. The spreads of `arrival`, `clock_arrival` and
        /// `value`, and the part of them both clocks share, which is taken out again
        /// (like `credit`, only for one path's check).
        double sigmas = 0;
        Spread arrival_spread;
        Spread clock_spread;
        Spread value_spread;
        Spread shared_spread;

        /// @brief How the slack varies, its variance, and what that takes off the mean slack.
        Spread spread() const { return arrival_spread + clock_spread + value_spread - shared_spread; }
        double variance() const { return std::max(0.0, spread().variance); }
        double margin() const { return search::margin(sigmas, spread()); }

        bool at_latch() const { return opens == opens; }
        /// @brief How long after the latch opened the data came; 0 when it waited.
        /// With statistical timing, as late as it may come.
        double borrowed() const { return at_latch() ? std::max(0.0, arrival + search::margin(sigmas, arrival_spread) - opens) : 0.0; }

        double mean_slack() const { return mm == delaycalc::late ? required - arrival : arrival - required; }
        double slack() const { return sigmas == 0 ? mean_slack() : mean_slack() - margin(); }
        void add_credit(double more, const Spread &shared)
        {
            credit += more;
            required += mm == delaycalc::late ? more : -more;
            shared_spread += shared;
        }
    };

    /// @brief An endpoint's worst slack in one path group.
    struct EndpointSlack
    {
        graph::VertexId endpoint = graph::none;
        int mm = delaycalc::late;
        int group = 0;
        double slack = 0;
    };

    struct SlackSummary
    {
        std::size_t endpoints = 0;
        std::size_t violations = 0;
        /// @brief The worst slack (WNS when negative); infinite with no endpoint.
        double worst = std::numeric_limits<double>::infinity();
        /// @brief The sum of the endpoints' negative slacks.
        double total_negative = 0;

        /// @brief Counts one more endpoint.
        void add(double slack)
        {
            ++endpoints;
            worst = std::min(worst, slack);
            if (slack < 0)
            {
                ++violations;
                total_negative += slack;
            }
        }
    };

    /// @brief At how many endpoints an exception matches a path that is checked, and at how
    /// many it decides anything there: no other one wins.
    struct ExceptionUse
    {
        std::size_t matched = 0;
        std::size_t decided = 0;
    };

    struct SlackInputs
    {
        std::shared_ptr<const Arrivals> arrivals;
        /// @brief The corner's early and late bindings, and the libraries they
        /// point into (kept with them).
        std::shared_ptr<const graph::CornerBinding> binding[2];
        std::shared_ptr<const le::liberty::CompiledLibraries> libraries;
        /// @brief The scenario's analyses.
        bool setup = true;
        bool hold = true;
        /// @brief clock_lcm_limit.
        int edge_limit = 1000;
        /// @brief shared_clock_credit, shared_clock_credit_edges either and shared_clock_credit_below.
        bool crpr = false;
        bool crpr_any_transition = false;
        double crpr_threshold = 0;

        bool operator==(const SlackInputs &) const = default;
    };

    /// @brief What an update did.
    struct SlackChanges
    {
        bool full = false;
        /// @brief How many vertices' required times were worked out, and how many
        /// endpoints were gone back from for clock reconvergence pessimism.
        std::size_t worked_out = 0;
        std::size_t refined = 0;
    };

    class Slacks
    {
    public:
        /// @brief `root` is read while it runs (the constraint objects); nothing
        /// is kept from it. Errors: what would make the slack wrong because STA
        /// doesn't time it yet (some derates, set_max_delay and
        /// set_min_delay, STA-SRC-019), and an output delay relative to
        /// nothing (STA-SRC-014, -015).
        static Result<std::shared_ptr<const Slacks>> run(const le::Root &root, SlackInputs inputs, util::Executor *executor, util::MessageLog *messages);

        /// @brief run(), from the `previous` result, of delays, clock arrivals and
        /// arrivals that changed since as given. Works everything out again when a
        /// check, a clock pair or an option changes, or when more than `full_above`
        /// vertices would be. Uses up `previous` when nobody else holds it.
        static Result<std::shared_ptr<const Slacks>> update(const le::Root &root, std::shared_ptr<const Slacks> previous, SlackInputs inputs,
                                                            const delaycalc::DelayChanges &delays, const ClockChanges &clocks, const ArrivalChanges &arrivals,
                                                            std::size_t full_above, util::Executor *executor, util::MessageLog *messages, SlackChanges &changes);
        /// @brief Lets go of the arrivals when nobody else holds `result`, so that
        /// they can be updated in place; it is then only good for update().
        static void release(const std::shared_ptr<const Slacks> &result);

        const SlackInputs &inputs() const { return in_; }
        const Arrivals &arrivals() const { return *in_.arrivals; }
        const std::shared_ptr<const Arrivals> &arrivals_ptr() const { return in_.arrivals; }

        /// @brief The required time of arrivals().at(v)[i], after its launch
        /// edge: the latest a late arrival may be, or the earliest an early one.
        /// NaN where nothing constrains it. Clock reconvergence pessimism is still
        /// in it and in slack(): what paths get back differs from path to path. With
        /// statistical timing it is the mean, and slack() is a bound no path is worse than.
        double required(graph::VertexId v, std::size_t i, int mm, int rf) const { return required_[in_.arrivals->first(v) + i].v[mm][rf]; }
        /// @brief The slack of arrivals().at(v)[i]; NaN for none.
        double slack_of(graph::VertexId v, std::size_t i, int mm, int rf) const;
        /// @brief A vertex's worst slack over its arrivals; NaN for none.
        double slack(graph::VertexId v, int mm, int rf) const;
        double slack(graph::VertexId v, int mm) const;

        /// @brief Each endpoint's worst slack per analysis and path group, by
        /// endpoint, then analysis, then group. Without clock reconvergence
        /// pessimism, and with statistical timing its worst path's own, where that slack
        /// is below crpr_threshold or may be the worst of its analysis and group; others
        /// may be better than it says.
        const std::vector<EndpointSlack> &endpoints() const { return endpoints_; }
        /// @brief Of one path group; or of them all (-1), where an endpoint
        /// counts once, with its worst.
        SlackSummary summary(int mm, int group = -1) const;
        /// @brief Of each path group, by its number.
        std::vector<SlackSummary> summaries(int mm) const;

        /// @brief Path groups: each clock's (its index), for the paths it
        /// captures, then those below, then group_path's.
        int group_count() const { return clock_count() + 3 + static_cast<int>(in_.arrivals->exceptions().groups().size()); }
        int async_group() const { return clock_count(); }
        /// @brief Whether a pin's data gates a clock in a plain cell, and is checked for it.
        bool gates_clock(graph::VertexId v) const { return std::ranges::binary_search(gate_checks_, v, {}, &GateCheck::enable); }
        /// @brief Whether it is checked against that clock pin of the cell.
        bool gates_clock(graph::VertexId v, graph::VertexId clock_pin) const
        {
            const auto here = std::ranges::equal_range(gate_checks_, v, {}, &GateCheck::enable);
            return std::ranges::contains(here, clock_pin, &GateCheck::clock_pin);
        }
        int clock_gating_group() const { return clock_count() + 1; }
        int default_group() const { return clock_count() + 2; }
        std::string group_name(int group) const;

        /// @brief Every check of a vertex's arrivals, in a fixed order.
        void for_each_check(graph::VertexId v, const std::function<void(const Check &)> &fn) const;

        /// @brief An arrival that a check at the same pin leaves out.
        struct LeftOut
        {
            /// @brief The check, as in Check.
            CheckKind kind{};
            int mm = delaycalc::late;
            graph::VertexId clock_vertex = graph::none, against = graph::none;
            /// @brief The clocks that launch and capture.
            int launch = -1, capture = -1;
            /// @brief The false path; null: set_clock_groups keeps the clocks apart.
            const Exception *false_path = nullptr;
        };
        /// @brief Those at a vertex, in a fixed order, maybe repeated. False paths only with
        /// ArrivalOptions::every_exception: without it most of them end on the way.
        void for_each_left_out(graph::VertexId v, const std::function<void(const LeftOut &)> &fn) const;

        /// @brief With statistical timing, whether the library doesn't say how one of the graph's
        /// setup, hold, recovery, removal or other data checks varies: it counts as exact.
        bool lacks_variation(std::uint32_t check) const;
        /// @brief The library's time for one of the graph's checks, with its derate or as overridden,
        /// for data that switches with `slew` (canonical): Check::value and value_spread. NaN: it has none.
        struct LibraryCheck
        {
            double value = std::numeric_limits<double>::quiet_NaN();
            Spread spread;
        };
        LibraryCheck library_check(std::uint32_t check, int mm, int rf, int clock_rf, double slew) const;

        /// @brief Whether a clock's edge checks the data at a vertex, any clock's, whatever clock
        /// groups and exceptions make of it.
        bool captures(graph::VertexId v) const;

        /// @brief Of each of arrivals().exceptions().all(). The arrivals have to be with
        /// ArrivalOptions::every_exception; without it false paths aren't seen.
        std::vector<ExceptionUse> exception_uses() const;

        struct Credit
        {
            double time = 0;
            Spread spread;
        };
        /// @brief What clock reconvergence pessimism removal gives back to the
        /// paths of one check, by where they start.
        class Credits
        {
        public:
            Credits(const Slacks &slacks, const Check &check);
            /// @brief False when no path of the check gets any.
            bool any() const { return crpr_ != nullptr; }
            /// @brief For a path that starts by `start`, never negative.
            Credit of(const Fanin &start);

        private:
            const Crpr *crpr_ = nullptr;
            bool late_ = false, same_edge_ = false, varied_ = false;
            double most_ = 0;
            Crpr::Way capture_, launch_;
        };

    private:
        friend class SlackBuilder;
        struct Value
        {
            double v[2][2];
        };
        // A launching clock edge against a capturing one.
        struct Pair
        {
            // The exceptions that match on the edges alone.
            std::vector<std::uint32_t> exceptions;
            // Not between clocks set_clock_groups keeps apart.
            bool timed = true;
            Relation relation;
            // set_clock_uncertainty -from/-to (NaN: none) and set_clock_jitter
            // (which an edge doesn't have against itself).
            double between[2] = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
            double jitter[2] = {0, 0};
        };
        // An output delay on a vertex (clock -1: none): what `required` is relative to, and
        // its value (NaN for a case not given), [early/late][data transition].
        struct Output
        {
            graph::VertexId vertex;
            int clock;
            int edge;
            double reference[2];
            Spread spread[2]; // of `reference`
            Value value;
        };

        // A set_data_check of one pair of pins, analysis and transition at `from`.
        struct DataCheck
        {
            graph::VertexId to;
            graph::VertexId from;
            // -clock: only what this one launches counts at `from`; -1 for any.
            int clock;
            int mm;
            int from_rf;
            double value[2]; // by the transition at `to`; NaN: none
        };

        // What a ClockGate asks of its enable, for one clock at its clock pin.
        struct GateCheck
        {
            graph::VertexId enable;
            graph::VertexId clock_pin;
            int clock;
            // The clock pin's transition from which on the enable must hold still.
            int opens;
            double value[2][2]; // by early/late and the enable's transition
        };

        int clock_count() const { return static_cast<int>(in_.arrivals->clocks().network().clocks().size()); }
        // A clock of -1 has a place too.
        std::size_t pair_index(int clock, int edge, int to_clock, int to_edge) const
        {
            const std::size_t n = 2 * static_cast<std::size_t>(clock_count() + 1);
            return (2 * static_cast<std::size_t>(clock + 1) + static_cast<std::size_t>(edge)) * n + 2 * static_cast<std::size_t>(to_clock + 1) +
                   static_cast<std::size_t>(to_edge);
        }
        // Calls fn(clock, edge, arrival, its spread) for what a clock launches that gets to `from`,
        // as data or as the clock itself.
        template <typename Fn>
        void each_reference(graph::VertexId from, int only_clock, int mm, int rf, Fn fn) const;
        template <typename Fn>
        void each_capture(graph::VertexId v, Fn fn) const;
        template <typename Fn>
        void each_check(graph::VertexId v, Fn fn) const;

        SlackInputs in_;
        // Null with shared_clock_credit off, or when there is nothing to give back.
        std::shared_ptr<Crpr> crpr_;
        // What it was made from, for update().
        std::shared_ptr<const ClockNetwork> network_;
        // Those that meet at a check: pair_of_[pair_index()] is the pair's
        // place in pairs_ (graph::none: they never meet).
        std::vector<std::uint32_t> pair_of_;
        std::vector<Pair> pairs_;
        // set_clock_uncertainty on clocks, [clock][clock edge][early/late], and
        // on pins: per clock and point, or empty where no pin has one (NaN: none).
        std::vector<Value> clock_uncertainty_;
        std::vector<std::vector<Value>> pin_uncertainty_;
        // Sorted by vertex, then in the order they were set.
        std::vector<Output> outputs_;
        // Sorted by `to`.
        std::vector<DataCheck> data_checks_;
        // Sorted by `enable`.
        std::vector<GateCheck> gate_checks_;
        // The pins that libraries' checks are against as data, in order.
        std::vector<graph::VertexId> data_related_;
        // set_max_time_borrow: on latches' data and enable pins, on those of
        // the cells it names, and by clock (NaN: none). The first wins.
        std::unordered_map<graph::VertexId, double> pin_borrow_, cell_borrow_;
        std::vector<double> clock_borrow_;
        double borrow_limit(graph::VertexId data, graph::VertexId enable, int clock) const;
        std::vector<Value> required_;
        // The worst() spread from there on, with the check's and its clock's, and its third
        // moments; empty when timing isn't statistical, and the second unless ClockArrivals::skewed().
        std::vector<Value> required_variance_, required_third_;
        Spread required_spread(std::size_t place, int mm, int rf) const
        {
            return {required_variance_[place].v[mm][rf], required_third_.empty() ? 0 : required_third_[place].v[mm][rf]};
        }
        std::vector<EndpointSlack> endpoints_;
        // Beside endpoints_: the slack with all pessimism in it, and with none
        // (NaN: not worked out).
        std::vector<double> plain_, exact_;
        // Where exact_ is only a bound: its paths are too many (statistical timing).
        std::vector<std::uint8_t> bound_;
        void report_bounds(util::MessageLog *messages) const;
        void report_exact_checks(util::MessageLog *messages) const;
        // What was said about the constraints: the same until they change.
        util::HeldMessages said_;
    };
}
