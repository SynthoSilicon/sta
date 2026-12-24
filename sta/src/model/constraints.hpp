#pragma once
// Checks on constraint objects (plan §5.4.4): registered as create and
// update checks, so an SDC command and the generated update_sta_* commands
// refuse the same inconsistencies.

#include "util/error.hpp"

#include <le/extension.hpp>

#include <optional>

namespace sta::model
{
    /// @brief What's wrong with a clock: no name (STA-SDC-033), or
    /// one of STA's own path groups' (STA-SDC-059); a
    /// non-positive period or bad waveform (STA-SDC-030); a generated clock
    /// without exactly one of divide_by, multiply_by, edges, or with
    /// inconsistent options (STA-SDC-031), or without a master (STA-SDC-032).
    std::optional<Error> check_clock(const le::StaClockData &clock);

    /// @brief What's wrong with a set_sense: -type data with anything but
    /// -stop_propagation (STA-SDC-039).
    std::optional<Error> check_clock_sense(const le::StaClockSenseData &sense);

    void register_constraint_checks(le::ext::Registry &registry);
}
