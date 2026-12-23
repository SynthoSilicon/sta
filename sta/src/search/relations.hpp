#pragma once
// Which edges a check compares (plan §5.8.4, STA-062): from the launching and
// the capturing clock's waveforms, how long after the launch edge the setup
// edge comes, and where the hold edge is. Plain values in and out.

#include <span>
#include <vector>

namespace sta::search
{
    /// @brief A clock's edges of one kind: waveform[edge], waveform[edge + 2],
    /// ... (a waveform may have several pulses), again every period.
    struct EdgeTrain
    {
        std::span<const double> waveform;
        int edge = 0; ///< rise 0, fall 1
        double period = 0;
    };

    /// @brief set_multicycle_path's effect on a relation.
    struct Multicycle
    {
        /// @brief The setup multiplier: the capture edge moves `setup - 1`
        /// capture periods later; with `setup_start`, the launch edge that many
        /// launch periods earlier.
        int setup = 1;
        bool setup_start = false;
        /// @brief The hold multiplier: the hold edge, which follows the setup
        /// edge, moves back by `hold` launch periods; with `hold_end`, capture
        /// periods.
        int hold = 0;
        bool hold_end = false;
    };

    struct Relation
    {
        /// @brief The capture edge's time minus the launch edge's: the
        /// smallest for setup, the largest for hold.
        double setup = 0;
        double hold = 0;
        /// @brief The launch edges those were found at, within the clocks'
        /// common period, before any multicycle.
        double setup_launch = 0;
        double hold_launch = 0;
        /// @brief False when the clocks' common period has more edges than the
        /// limit: only the launch edges of one period were looked at.
        bool expanded = true;
    };

    /// @brief Both trains need a positive period and an edge of their kind.
    Relation relate(const EdgeTrain &launch, const EdgeTrain &capture, const Multicycle &multicycle, int edge_limit);

    /// @brief What relate() gives with a multicycle, from what it gives without:
    /// whole periods later or earlier are edges again, so only the distances move.
    Relation moved(const Relation &relation, const Multicycle &multicycle, double launch_period, double capture_period);

    /// @brief For a latch, whose setup edge is its closing one: how long after
    /// the launch edge the opening edge before it comes, the smallest over the
    /// launch edges.
    double opening_relation(const EdgeTrain &launch, const EdgeTrain &closing, const EdgeTrain &opening, int edge_limit);
}
