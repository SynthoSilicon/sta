#pragma once
// A timing path timed again on its own (plan §5.9.5, STA-114). The graph has one slew at each
// pin, the worst of all the paths through it, and with depth derates one factor for each cell, for
// the shallowest and widest of them. Here every delay of the data part has the slew that the path
// itself gives, the derates of the path's own depth and distance, and the check at the
// end the path's slew.
//
// No path comes out worse than in the graph: where its own delay would be worse (a table that isn't
// monotonic) the graph's stays. What a path gains is taken off its arrivals, so that a
// path that gains nothing keeps every bit.
//
// Crosstalk is that of the path's own switching times. The latest start alone will do for late data: against
// the same neighbours a net that starts sooner never ends later. So does the earliest for early data.
//
// The clocks' ways, a latch's borrowed time and overrides stay the graph's.

#include "search/depth_derates.hpp"
#include "search/path_switching.hpp"
#include "search/slacks.hpp"

#include <span>
#include <vector>

namespace sta::search
{
    struct PathPoint;

    class PathRecalc
    {
    public:
        /// @brief Both have to outlive it; a null `crosstalk` keeps the graph's.
        PathRecalc(const Slacks &slacks, const PathCrosstalk &crosstalk);

        /// @brief Times a path's points again, from the slew of the first. `launch`: its arrivals' tag. Not for
        /// several threads at once.
        void time(std::span<PathPoint> points, int mm, TagId launch);
        /// @brief Gives a check, whose arrival, credit and limits are set, the library's time for data
        /// that switches with the slew of the path's `end`.
        void check(Check &check, const PathPoint &end) const;

    private:
        const Slacks &slacks_;
        const PathCrosstalk &crosstalk_;
        const ClockArrivals &clocks_;
        const Derates &derates_;
        const delaycalc::DelayCalc &delays_;
        const graph::TimingGraph &graph_;
        const graph::CornerBinding *binding_[2];
        DepthTables tables_;
        DepthTables::Choice nets_;
        std::vector<netlist::Index> leaves_; // of the path

        Extent extent(std::span<const PathPoint> points);
        double factor(const PathPoint &p, int mm, const Extent &extent);
        // Statistical timing's factor by distance for a path this wide over the graph's.
        double distance_factor(const PathPoint &p, int mm, const Extent &extent);
        // The crosstalk on the net edge to `p`, no worse than the graph's; `own` is when it switches, if that counts.
        PathNoise noise(const PathPoint &from, const PathPoint &p, int mm, const Tag &launch, PathSwitching &own) const;
    };
}
