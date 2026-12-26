#pragma once
// A timing path as the objects of a snapshot (StaPath and its StaPathSteps), or a
// clock's check (StaClockCheck), and back: what a report needs of one is in both.

#include "report/path_names.hpp"
#include "results/stored_calculation.hpp"
#include "search/paths.hpp"

#include <le/extension.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sta::results
{
    /// @brief A path's object, and its points for each of the path's lists. Their
    /// owners aren't set yet.
    struct PathObjects
    {
        le::StaPathData path;
        std::vector<le::StaPathStepData> points, launch_clock, capture_clock, launch_master, capture_master;
        /// @brief How the steps' delays were worked out, when asked for: by the step's place
        /// among all of them, list after list in the order above.
        std::vector<std::pair<std::size_t, CalculationObjects>> calculations;
    };
    /// @brief `slew`: what canonical transition times count with between the thresholds they are shown at.
    /// `calculations`: made of this path, or null for none.
    PathObjects to_objects(const search::TimingPath &path, const report::LiveNames &names, double slew, const Calculations *calculations = nullptr);

    /// @brief A stored path, with its own numbers for vertices, clocks and the group.
    /// Its transition times are between the thresholds they were stored with.
    struct StoredPath
    {
        search::TimingPath path;
        std::shared_ptr<const report::PathNames> names;
    };
    /// @brief It holds what the objects do, and stays valid without them.
    StoredPath from_objects(const le::Root &root, le::StaPathId id);

    struct ClockCheckObjects
    {
        le::StaClockCheckData check;
        std::vector<le::StaPathStepData> start_clock, end_clock, start_master, end_master;
    };
    ClockCheckObjects to_objects(const search::Slacks &slacks, const search::PulseCheck &check, const std::shared_ptr<const report::LiveNames> &names, double slew);
    /// @brief As a report has one of the timing; without the numbers of its pins.
    report::NamedPulse from_objects(const le::Root &root, le::StaClockCheckId id);
}
