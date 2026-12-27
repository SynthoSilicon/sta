#pragma once
// How deep and how wide the paths through each cell and net are, for derates that
// depend on it (plan §5.9.2, STA-111). Of all the paths through a cell the
// fewest cells (each arc counts its Liberty ocv_arc_depth, 1 by default) and the
// box around everything they may go through: no single path has fewer or is wider, so with
// tables that ask for more the shallower and the wider a path is, no path gets less than its own.
//
// Data and the clock's way to a register count apart: data from the clock
// pin that launches it, a clock from its source.
//
// Where cells are is the lower left corner of their Placement in the top design's Layout.

#include "search/clock_network.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sta::search
{
    struct Extent
    {
        /// @brief At least 0; the arcs' own sum when nothing timed goes through.
        double depth = 0;
        /// @brief In metres.
        double distance = 0;
        bool operator==(const Extent &) const = default;
    };

    struct PathExtents
    {
        /// @brief By leaf, as part of a clock's way (PathUse::clock) and of data.
        std::vector<Extent> cells[2];
        /// @brief By net; empty unless asked for.
        std::vector<Extent> nets[2];
        /// @brief By leaf: a bit (1 << PathUse) for each use some path has of it.
        std::vector<std::uint8_t> used;
        /// @brief Leaves without a location, of those that any path goes through, and the first.
        std::size_t unplaced = 0;
        netlist::Index first_unplaced = netlist::none;
    };

    struct ExtentInputs
    {
        const ClockNetwork &network;
        /// @brief The corner's, early and late: for the arcs' depths.
        const graph::CornerBinding *binding[2];
        /// @brief The distance of paths none of whose cells is placed, in metres.
        double default_distance = 0;
        bool nets = false;
    };
    /// @brief `root` is read while it runs: the Placements and the input and output delays.
    PathExtents path_extents(const le::Root &root, const ExtentInputs &in, util::Executor *executor);
}
