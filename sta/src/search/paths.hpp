#pragma once
// The worst timing paths of one scenario (plan §5.8.10, STA-067): the k worst
// per endpoint and path group, in exact slack order. A path is its endpoint's
// check and one way back to a startpoint. The arrivals bound every way to
// a pin exactly, so the search only looks at paths it returns, and at those the
// query makes it skip.
//
// With statistical timing a path's slack isn't a sum along it. The search then
// goes by one that is: the variance V costs V / (2 * sqrt(V0)) for each standard
// deviation asked for, a tangent to its square root, which is never less. V0 is
// the variance of the worst path, where the two are the same. A third moment K takes K / V off
// the slack (spread.hpp). With K / V between the least and the most of any part of any path,
// that is no more than K / V0 and another line in V (PathFinder::Price). Paths wait until
// none that comes later can be worse.
//
// Recalc::worst looks for the worst paths timed again on their own (path_recalc.hpp) in the
// same way: none of them gets worse by it, so the graph's slack is their bound.

#include "search/point_set.hpp"
#include "search/path_switching.hpp"
#include "search/pulses.hpp"
#include "search/slacks.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace sta::search
{
    /// @brief What a path's check is there for; each has a setup and a hold side.
    enum class CheckClass : std::uint8_t
    {
        data,         ///< a register's or a latch's data, or an output delay
        async,        ///< recovery and removal
        clock_gating, ///< an integrated clock-gating cell's or a plain gate's enable
        data_to_data, ///< data against other data
        nochange,     ///< data that holds still during a clock's pulse
    };
    inline constexpr std::size_t check_classes = 5;
    CheckClass check_class(const graph::TimingGraph &graph, const Check &check);

    /// @brief Which paths are timed again on their own (path_recalc.hpp).
    enum class Recalc : std::uint8_t
    {
        off,
        listed, ///< those the graph's slacks choose
        worst,  ///< as many as it takes to be sure of the worst with their own slack
    };

    struct PathQuery
    {
        /// @brief A startpoint (a register's clock pin, an input, a clock's
        /// source for the clock as data) or launching clock edge in it, or an
        /// output of the register that launches the path, which leaves through it.
        std::optional<PointSet> from;
        /// @brief Each in order: a pin of the data path (or its startpoint).
        std::vector<PointSet> through;
        /// @brief An endpoint or a capturing clock edge in it.
        std::optional<PointSet> to;
        /// @brief Path groups (Slacks::group_name()'s numbers); empty: all.
        std::vector<int> groups;
        bool setup = true;
        bool hold = true;
        /// @brief Instead of checked paths those that nothing checks where they end, latest
        /// first: `setup` and `hold` don't count, and a path's slack is less its arrival.
        /// Paths no clock launches are there only with ArrivalOptions::unconstrained.
        bool unconstrained = false;
        /// @brief Count the limits below for each CheckClass on its own.
        bool by_class = false;
        /// @brief The most paths per path group and analysis, and per
        /// endpoint in each of those.
        std::size_t max_paths = 1;
        std::size_t nworst = 1;
        /// @brief Only the worst of the paths over the same pins, which differ
        /// in transitions, arcs or clock edges.
        bool unique_pins = false;
        /// @brief Only slack below, and above, these (exclusive).
        std::optional<double> slack_lesser_than;
        std::optional<double> slack_greater_than;
        /// @brief The most paths to skip at one endpoint (unique_pins,
        /// slack_greater_than) before giving up on it (STA-SRC-026); with statistical
        /// timing also the most to find beyond nworst before any is sure to be the worst.
        std::size_t skip_limit = 10000;
        /// @brief Slacks, and the limits on them, are then the paths' own.
        Recalc recalc = Recalc::off;
        /// @brief With `recalc`: the crosstalk at the path's own switching times
        /// (Engine::path_crosstalk()); null keeps the graph's.
        PathCrosstalk crosstalk;
        /// @brief The most paths Recalc::worst times again at one endpoint before giving up on
        /// surer ones (STA-SRC-034).
        std::size_t recalc_limit = 10000;
    };

    struct PathPoint
    {
        graph::VertexId vertex = graph::none;
        int rf = 0;
        /// @brief The edge the path came through; none at its start.
        graph::EdgeId edge = graph::none;
        /// @brief After the launch edge, and after the point before.
        double arrival = 0;
        double incr = 0;
        /// @brief The ideal network latency in `incr`, of a clock's master.
        double network_latency = 0;
        /// @brief The derate in `incr`, of the edge's delay.
        double derate = 1;
        /// @brief The part of `incr` that is crosstalk, with its own derate.
        double crosstalk = 0;
        /// @brief With statistical timing: how `arrival` and `incr` vary.
        Spread spread;
        Spread incr_spread;
        /// @brief Canonical, the worst at the pin; the path's own when it is timed again.
        double slew = 0;
        /// @brief A pin that drives a net: what it drives.
        double capacitance = 0;
        std::uint32_t fanout = 0;
        /// @brief It came through a net with RC (delaycalc::DelayCalc::has_rc).
        bool rc = false;
        /// @brief The edge's delay is overridden, or added to (StaDelayOverride).
        bool overridden = false;
        /// @brief The edge's delay isn't in `incr`: an ideal clock network.
        bool ideal = false;
        /// @brief Which of the edge's delays and the pin's slews it has: early or late.
        int mm = 0;
        /// @brief Timed again: what the path's own slew at the edge's input, and its own crosstalk, make of the
        /// edge, before derates. Not set where it has the graph's.
        struct Own
        {
            double in_slew = -1;
            double delay = 0;
            double slew = 0;
            /// @brief A net edge whose crosstalk is that of this switching (a clock of -1: the graph's).
            PathSwitching switching;
            bool given() const { return in_slew >= 0; }
            const PathSwitching *alone() const { return switching.clock >= 0 ? &switching : nullptr; }
            auto operator<=>(const Own &) const = default;
        };
        Own own;
    };

    /// @brief What a clock's way to a pin starts from.
    struct ClockOrigin
    {
        /// @brief Its source's latency; the rest of the first point's arrival
        /// is the port's drive.
        double latency = 0;
        /// @brief Delays count somewhere on its way; else its network is ideal.
        bool propagated = false;
        /// @brief A generated clock whose latency comes from its master: the
        /// way from the first master's source to its own (where its own way
        /// starts), and that master's source latency.
        std::vector<PathPoint> master;
        double master_latency = 0;
    };

    struct TimingPath
    {
        /// @brief The check, with this path's own arrival.
        Check check;
        /// @brief How the path starts: from an input delay, a register's
        /// clock pin (points begin at that pin), a clock used as data, or a
        /// latch's data pin, where data came while the latch was open (borrow).
        Fanin::Kind start = Fanin::Kind::start;
        /// @brief From the startpoint to the endpoint.
        std::vector<PathPoint> points;
        /// @brief The launching clock's way to the startpoint, and the
        /// capturing one's to the check's clock pin: the worst way through
        /// their own networks (one of them, where several tie); a generated
        /// clock's way from its master is in the origin. Empty for none (an input or
        /// output delay, no clock, or a delay that ignores clock latency).
        std::vector<PathPoint> launch_clock;
        std::vector<PathPoint> capture_clock;
        ClockOrigin launch_origin;
        ClockOrigin capture_origin;
        /// @brief From an input delay: the clock latency it is relative to, and
        /// the delay. The rest of the first arrival is the port's drive.
        double input_reference = 0;
        double input_external = 0;
        /// @brief How much later than the latch it starts at opened the data
        /// came there (borrow). The launching clock's way is the early one to the
        /// latch's enable, which that counts from.
        double borrowed = 0;
        /// @brief Timed again: the slack it has in the graph, never the better one.
        std::optional<double> slack_before;

        double graph_slack() const { return slack_before.value_or(slack()); }
        double slack() const { return check.slack(); }
    };

    /// @brief Setup paths, then hold paths; each by group, then slack, worst
    /// first. The same for the same input every time.
    std::vector<TimingPath> find_paths(const Slacks &slacks, const PathQuery &query, util::Executor *executor = nullptr,
                                       util::MessageLog *messages = nullptr);

    /// @brief An endpoint's worst slack over its checks of one class.
    struct ClassSlack
    {
        graph::VertexId endpoint = graph::none;
        int mm = delaycalc::late;
        CheckClass check{};
        double slack = 0;
    };
    /// @brief Slacks::endpoints() by class rather than path group: by endpoint, setup
    /// first, then class. Finds paths only where one group has checks of several classes.
    /// `failing`: only those below 0, without a look at endpoints that have none.
    std::vector<ClassSlack> class_slacks(const Slacks &slacks, util::Executor *executor = nullptr, util::MessageLog *messages = nullptr, bool failing = false);

    /// @brief The clock's ways to the two ends of a pulse check, as a TimingPath has
    /// them; empty for a period, which is the same everywhere.
    struct PulseWays
    {
        std::vector<PathPoint> start, end;
        ClockOrigin start_origin, end_origin;
    };
    PulseWays pulse_ways(const Slacks &slacks, const PulseCheck &check);

    /// @brief Whether a query that limits paths takes a clock's check too: by its slack,
    /// its clock's group, and `to`, its pin or clock. None is on a path from or through anything.
    bool takes(const PathQuery &query, const graph::TimingGraph &graph, const PulseCheck &check);
}
