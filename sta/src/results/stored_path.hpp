#pragma once
// A timing path as the objects of a snapshot (StaTimingPath and its StaTimingPoints),
// and back: what a report needs of one is in both.

#include "report/path_names.hpp"
#include "search/paths.hpp"

#include <le/extension.hpp>

#include <memory>
#include <string>
#include <vector>

namespace sta::results
{
    /// @brief A path's object, and its points for each of the path's lists. Their
    /// owners aren't set yet.
    struct PathObjects
    {
        le::StaTimingPathData path;
        std::vector<le::StaTimingPointData> points, launch_clock, capture_clock, launch_master, capture_master;
    };
    /// @brief `slew`: what canonical transition times count with between the thresholds they are shown at.
    PathObjects to_objects(const search::TimingPath &path, const report::LiveNames &names, double slew);

    /// @brief A stored path, with its own numbers for vertices, clocks and the group.
    /// Its transition times are between the thresholds they were stored with.
    struct StoredPath
    {
        search::TimingPath path;
        std::shared_ptr<const report::PathNames> names;
    };
    /// @brief It holds what the objects do, and stays valid without them.
    StoredPath from_objects(const le::Root &root, le::StaTimingPathId id);
}
