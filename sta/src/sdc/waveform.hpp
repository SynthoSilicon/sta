#pragma once
// Generated clock waveforms (plan §5.4.5, §5.8.2): used when
// create_generated_clock runs, if the master is known, and again when clocks
// are propagated (the master may have changed since).

#include <le/extension.hpp>

#include <vector>

namespace sta::sdc
{
    /// @brief Sets a generated clock's period and waveform from its master's:
    /// -divide_by, -multiply_by (-duty_cycle) or -edges (-edge_shift), after
    /// -preinvert and before -invert. Does nothing, and returns false, when
    /// the master has no period or the clock none of those options.
    bool derive_waveform(le::StaClockData &clock, double master_period, std::vector<double> master_waveform);

    /// @brief Whether a waveform is usable: an even number of increasing
    /// edges within one positive period.
    bool valid_waveform(double period, const std::vector<double> &waveform);
}
