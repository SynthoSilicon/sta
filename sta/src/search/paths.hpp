#pragma once
// The worst timing paths of one scenario (plan §5.8.10, STA-067): the k worst
// per endpoint and path group, in exact slack order. A path is its endpoint's
// check and one way back to a startpoint. The arrivals bound every way to
// a pin exactly, so the search only looks at paths it returns, and at those the
// query makes it skip.

#include "search/point_set.hpp"
#include "search/slacks.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <optional>
#include <vector>

namespace sta::search
{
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
        /// slack_greater_than) before giving up on it (STA-SRC-026).
        std::size_t skip_limit = 10000;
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
        /// @brief Canonical, the worst at the pin.
        double slew = 0;
        /// @brief A pin that drives a net: what it drives.
        double capacitance = 0;
        std::uint32_t fanout = 0;
        /// @brief It came through a net with RC (delaycalc::DelayCalc::has_rc).
        bool rc = false;
        /// @brief The edge's delay is overridden, or added to (StaDelayOverride).
        bool overridden = false;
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

        double slack() const { return check.slack(); }
    };

    /// @brief Setup paths, then hold paths; each by group, then slack, worst
    /// first. The same for the same input every time.
    std::vector<TimingPath> find_paths(const Slacks &slacks, const PathQuery &query, util::Executor *executor = nullptr,
                                       util::MessageLog *messages = nullptr);
}
