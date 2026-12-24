#pragma once
// What neighbours switching together with a net do to its delay and slew at one
// receiver (plan §5.10.3, STA-122): the victim's own waveform with each
// aggressor's noise pulse, aligned as badly as the times it may switch
// allow. Plain values in and out: no database, no graph.
//
// Voltages are fractions of the victim's transition done, as in
// delaycalc::WireModel; times are from the start of the victim driver's ramp.

#include "delaycalc/wire.hpp"
#include "si/victim.hpp"

#include <limits>
#include <span>
#include <vector>

namespace sta::si
{
    /// @brief When an aggressor's ramp may start, after the victim's does:
    /// from `first` to `last`, and again every `period`.
    struct SwitchingWindow
    {
        double first = -std::numeric_limits<double>::infinity();
        double last = std::numeric_limits<double>::infinity();
        /// @brief Infinite: once.
        double period = std::numeric_limits<double>::infinity();
    };

    /// @brief One aggressor of a victim.
    struct SwitchingAggressor
    {
        /// @brief Its noise at the receiver, per volt it swings.
        const Pulse *pulse = nullptr;
        /// @brief Its swing over the victim's.
        double swing = 1;
        /// @brief None: it never switches at a time that matters.
        std::span<const SwitchingWindow> windows;
    };

    /// @brief The victim's transition without its neighbours.
    struct VictimTransition
    {
        delaycalc::WireModel wire;
        /// @brief Its driver's canonical slew.
        double ramp = 0;
        /// @brief Where the receiver measures it.
        delaycalc::LoadFractions at;
    };

    struct Delta
    {
        /// @brief Added to the net's delay: 0 or more late, 0 or less early.
        double delay = 0;
        /// @brief Added to the receiver's canonical slew, likewise.
        double slew = 0;
        /// @brief When each aggressor's ramp starts for that; NaN for one that
        /// can't reach the victim's transition.
        std::vector<double> starts;
    };

    /// @brief The noise that peaks while the victim's transition is between
    /// this fraction from its start and from its end counts towards its delay. Later
    /// it is a glitch on a settled net, and the delay would have no limit.
    inline constexpr double settled_fraction = 0.05;

    /// @brief Late: every aggressor switches against the victim, for the latest
    /// crossing of the delay threshold. Early: every one switches with it, for
    /// the earliest.
    Delta crosstalk_delta(const VictimTransition &victim, std::span<const SwitchingAggressor> aggressors, bool late);
}
