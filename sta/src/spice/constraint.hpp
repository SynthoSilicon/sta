#pragma once
// Measures a setup, hold, recovery, removal or non-sequential check in SPICE (plan
// §5.16.5): a deck with the constrained edge at any margin from the related one, whether
// the cell still captures there, and the search for the smallest margin where it does.

#include "search/slacks.hpp"
#include "spice/bench.hpp"
#include "spice/bisect.hpp"
#include "spice/results.hpp"
#include "spice/sensitize.hpp"
#include "util/error.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sta::spice
{
    /// @brief What a simulation of a check said.
    struct Capture
    {
        /// @brief How long the first edge of the check's pair came before the second, at
        /// the cell's pins.
        double margin = 0;
        /// @brief The output ended at the level it should.
        bool level = false;
        /// @brief From the edge that makes it switch; empty when it didn't.
        std::optional<double> delay;
        /// @brief How far one that shouldn't switch went, as a part of its swing.
        double glitch = 0;
    };

    /// @brief One check's deck. Its parameter `sta_margin` says how long the first edge of
    /// the check's pair comes before the second, by STA's delays from the sources to the
    /// cell's pins; the deck measures what it really was there.
    struct ConstraintDeck
    {
        std::string text;
        /// @brief The text with another margin; to call when it is adjustable().
        std::string at(double margin) const;
        /// @brief Whether the text has the parameter: one from a file may not.
        bool adjustable() const;
        /// @brief STA-SPC-007 without a value that every such deck measures.
        Result<Capture> read(const Measurements &results) const;
        /// @brief Whether `at` meets the check, `ample` being the capture at a margin with
        /// room to spare (that itself, too, must have captured).
        bool passes(const Capture &at, const Capture &ample) const;

        /// @brief The margins between which the search goes.
        double ample = 0, none = 0;
        /// @brief STA's: the library's value at STA's slews, without derate.
        double value = 0;
        /// @brief A path's slack with a margin found: `slack_at_none` is the slack if there
        /// were no check, `most_slack` what a latch's borrowing limit leaves. NaN for a cell
        /// on its own.
        double slack_at_none = std::numeric_limits<double>::quiet_NaN(), most_slack = std::numeric_limits<double>::infinity();
        double slack(double margin) const { return std::min(most_slack, slack_at_none - margin); }
        /// @brief How closely, and what counts as failing (the setup's).
        double resolution = 0, pushout = 0, glitch_threshold = 0;
        /// @brief Whether the output it watches switches, its levels, and which it ends at.
        bool switches = false, ends_high = false;
        double low = 0, high = 0;
    };

    /// @brief The library's value for a check at two canonical slews; empty without a table.
    std::optional<double> check_value(const le::liberty::CompiledArc &arc, const delaycalc::Thresholds &thresholds, int related_rf, int rf, double related_slew, double constrained_slew);

    /// @brief Sets a deck's slack to that of a path's check with the margin in place of
    /// STA's setup or hold time. A latch's borrowing limit still holds (one that counts now
    /// may hide a credit, which this then leaves out).
    void set_slack(ConstraintDeck &deck, const search::Check &check);

    /// @brief How one pin of a check's pair is driven.
    struct PairPin
    {
        std::string source;    ///< the node of the source: the pin's own, or one further back
        Swing source_swing;
        bool inverted = false; ///< between the two
        Shape shape;           ///< of the source's last edge
        double crossing = 0;   ///< the part of it done when it crosses its threshold
        double lag = 0;        ///< from there to the pin's own threshold, by STA
        std::string pin;       ///< the node of the cell's pin
        double slew = 0;       ///< the source's, canonical
    };
    /// @brief The check of a cell on a bench whose nodes are there, but for those of the
    /// inputs that only change before.
    struct CheckBench
    {
        Bench &bench;
        const Netlisted &cell;
        const le::liberty::CompiledArc &arc;
        const Sensitization &way;
        bool related_rise = false, constrained_rise = false;
        PairPin related, constrained;
        std::vector<std::string> nodes; ///< by the cell's pins
        double load = 0;                ///< on the output it watches
        std::string name, where;        ///< the cell's, and a line for the deck
        double value = 0;
    };
    /// @brief STA-SPC-010 for an output with no level to watch.
    Result<ConstraintDeck> constraint_deck(const Setup &setup, CheckBench check);

    /// @brief A library cell's check at one point of its table, with the output it watches
    /// loaded by `load`. The slews are canonical.
    struct ConstraintPoint
    {
        const le::liberty::CompiledLibrary &library;
        const le::liberty::CompiledCell &cell;
        const le::liberty::CompiledArc &arc;
        bool related_rise = false, constrained_rise = false;
        double related_slew = 0, constrained_slew = 0;
        double load = 0;
    };
    /// @brief STA-SPC-010 when no values of the other pins make the check matter.
    Result<ConstraintDeck> constraint_deck(const le::Root &root, const Setup &setup, const CellNetlists &netlists, le::StaCornerId corner, const ConstraintPoint &point);

    struct Constraint
    {
        /// @brief The smallest margin that passed, within the setup's resolution, as
        /// measured at the cell's pins.
        double margin = 0;
        int simulations = 0;
    };

    /// @brief Simulates the decks until each one's margin is known, at most `at_once`
    /// simulations together, in `directory` (which exists; files `<name>_<try>` stay
    /// there). STA-SPC-015 when it always passes or never does, STA-SPC-016 when a
    /// simulation didn't end well, STA-SPC-007 for results that can't be read.
    std::vector<Result<Constraint>> measure_constraints(std::span<const ConstraintDeck> decks, std::span<const std::string> names, const Setup &setup,
                                                        const std::string &directory, std::size_t at_once);
}
