#pragma once
// How strongly a cell holds its output at a rail against noise (plan
// §5.10.2, STA-121), from the library. Plain values in and out: no database,
// no graph.

#include "delaycalc/nldm.hpp"

#include <liberty/compiled.hpp>

#include <optional>
#include <string_view>

namespace sta::si
{
    /// @brief Where noise takes a held net, in the order of Liberty's noise
    /// regions (`liberty::CompiledArc::steady_state_resistance`).
    enum class NoiseRegion : int
    {
        below_high = 0, ///< held high, pushed down
        above_low = 1,  ///< held low, pushed up
        above_high = 2, ///< held high, pushed above its supply
        below_low = 3,  ///< held low, pushed below ground
    };

    /// @brief Where a holding resistance came from, the best first.
    enum class HoldingSource : unsigned char
    {
        noise_current, ///< a CCS noise stage's dc_current
        steady_state,  ///< steady_state_resistance_*
        transition,    ///< the driver's transition tables
    };
    std::string_view holding_source_name(HoldingSource source);

    struct HoldingResistance
    {
        double ohms = 0;
        HoldingSource source = HoldingSource::transition;
    };

    /// @brief The input slew (canonical) and output load the transition
    /// tables are looked up at.
    struct DrivePoint
    {
        double in_slew = 0;
        double load = 0;
    };

    /// @brief The resistance `cell` holds its output `pin` with. A cell holds an
    /// output through different transistors depending on its inputs, which aren't
    /// known here, so it is the largest over the pin's stages and arcs: noise
    /// is never less than it can be. The best source that gives one is used for
    /// all of them:
    /// - dc_current: the slope of the last stage's output current over the
    ///   tenth of the supply next to the rail, on the region's side;
    /// - Liberty's steady-state resistance for the region;
    /// - driver_resistance() towards the rail at `point`.
    ///
    /// Empty when none does (a table that doesn't depend on its load, a pin
    /// nothing drives).
    std::optional<HoldingResistance> holding_resistance(const liberty::CompiledLibrary &library, const liberty::CompiledCell &cell, int pin,
                                                        NoiseRegion region, const delaycalc::Thresholds &thresholds, const DrivePoint &point);
}
