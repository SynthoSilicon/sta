#pragma once
// A timing path timed again on its own (plan §5.9.5, STA-114). The graph has one slew at each
// pin, the worst of all the paths through it, and with depth derates one factor for each cell, for
// the shallowest and widest of them. Here every delay of the data part has the slew that the path
// itself gives, the derate of the path's own depth and distance, and the check at the
// end the path's slew.
//
// No path comes out worse than in the graph: where its own delay would be worse (a table that isn't
// monotonic) the graph's stays. What a path gains is taken off its arrivals, so that a
// path that gains nothing keeps every bit.
//
// The clocks' ways, a latch's borrowed time, crosstalk and overrides stay the graph's.

#include "search/depth_derates.hpp"
#include "search/slacks.hpp"

#include <span>
#include <vector>

namespace sta::search
{
    struct PathPoint;

    class PathRecalc
    {
    public:
        /// @brief `slacks` has to outlive it.
        explicit PathRecalc(const Slacks &slacks);

        /// @brief Times a path's points again, from the slew of the first. Not for several threads at once.
        void time(std::span<PathPoint> points, int mm);
        /// @brief Gives a check, whose arrival, credit and limits are set, the library's time for data
        /// that switches with the slew of the path's `end`.
        void check(Check &check, const PathPoint &end) const;

    private:
        const Slacks &slacks_;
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
    };
}
