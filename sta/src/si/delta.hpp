#pragma once
// What neighbours switching together with a net do to its delay and slew at one
// receiver (plan §5.10.3, STA-122): the victim's own waveform with the noise of each
// aggressor, against a driver that saturates, aligned as badly as the times it may switch
// allow. Plain values in and out: no database, no graph.
//
// Voltages are fractions of the victim's transition done, as in
// delaycalc::WireModel; times are from the start of the victim driver's ramp.

#include "delaycalc/wire.hpp"
#include "si/saturating_driver.hpp"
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

    /// @brief One of the small neighbours that count together.
    struct SmallNeighbour
    {
        /// @brief Its part of their coupling, each counted by how far it swings; they add up to 1.
        double part = 0;
        std::vector<SwitchingWindow> windows;
    };

    /// @brief How much of what they would all do some neighbours count for: as much as a random number of
    /// them at three standard deviations, each switching with the chance `chance`. `sum` and `squares` are
    /// of their parts.
    double chance_part(double sum, double squares, double chance);

    /// @brief One aggressor of a victim, or its small neighbours together.
    struct SwitchingAggressor
    {
        /// @brief Its noise at the receiver, per volt it swings, with the victim's driver
        /// as a resistance.
        const Pulse *pulse = nullptr;
        /// @brief Its canonical slew, and the part of the victim's capacitance it couples to.
        double ramp = 0;
        double share = 0;
        /// @brief Its swing over the victim's.
        double swing = 1;
        /// @brief None: it never switches at a time that matters.
        std::span<const SwitchingWindow> windows;
        /// @brief Of the small ones together, instead of `windows`: the pulse is that of all of them at once, and at
        /// each time those that may switch then count, by chance_part().
        std::span<const SmallNeighbour> small = {};
        double chance = 1;

        bool switches() const { return !windows.empty() || !small.empty(); }
    };

    /// @brief The victim's transition without its neighbours.
    struct VictimTransition
    {
        delaycalc::WireModel wire;
        /// @brief Its driver's canonical slew.
        double ramp = 0;
        /// @brief The resistance the pulses have for its driver, times the net's capacitance.
        double tau = 0;
        /// @brief Its driver; one without a transition time (infinitely fast) is ideal.
        SaturatingDriver driver = SaturatingDriver::of(0, 0.2, 0.8);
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
        /// @brief How much of each one's noise that has: 1 but for small ones together.
        std::vector<double> parts;
    };

    /// @brief The noise that peaks while the victim's transition is between
    /// this fraction from its start and from its end counts towards its delay. Later
    /// it is a glitch on a settled net, and the delay would have no limit.
    inline constexpr double settled_fraction = 0.05;

    /// @brief Late: every aggressor switches against the victim, for the latest
    /// crossing of the delay threshold. Early: every one switches with it, for
    /// the earliest. Their peaks are put as near to one time as their windows allow, and that
    /// time is searched for the worst.
    Delta crosstalk_delta(const VictimTransition &victim, std::span<const SwitchingAggressor> aggressors, bool late);
}
