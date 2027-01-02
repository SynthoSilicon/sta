#pragma once
// How to make a cell's arc switch in a simulation (plan §5.16.4): the values its
// inputs start with, and the changes that lead to the one that is measured.

#include <le/liberty.hpp>
#include "spice/cell_logic.hpp"
#include "util/error.hpp"

#include <optional>
#include <span>
#include <vector>

namespace sta::spice
{
    struct Change
    {
        int pin = -1; ///< by the cell's index
        bool rise = false;
        bool operator==(const Change &) const = default;
    };

    /// @brief One pin changes at a time, each once the cell has settled, so nothing
    /// races but the pair that a check measures.
    struct Sensitization
    {
        /// @brief The inputs' first values, by the cell's pin index; empty for a pin
        /// that isn't driven: an output, or an inout pin that the arc doesn't need. An
        /// input that doesn't matter is 0, or its constant; a retention pin is as in
        /// normal use.
        std::vector<Bit> start;
        /// @brief The changes after that. The last is the measured one; for a check, the
        /// last two are: the constrained pin's then the related pin's for setup,
        /// recovery and non-sequential setup, the other way for hold and removal.
        std::vector<Change> changes;
        /// @brief The output to watch: the arc's, or for a check one that ends otherwise
        /// when the last two changes come in the wrong order.
        int output = -1;
        /// @brief Its level at the start and after each change.
        std::vector<Level> levels;
        /// @brief For a check, its level in the end when the order is wrong.
        Level violated = Level::unknown;
    };

    /// @brief Whether an arc of this type makes its output switch, so that a delay can be
    /// measured: not one that switches it off, nor a check.
    bool makes_output_switch(le::LibertyTimingType type);
    struct CheckType
    {
        bool related_rises = false;
        bool constrained_first = false; ///< setup, recovery; else hold, removal
    };
    /// @brief A check that sensitize() knows; empty for anything else.
    std::optional<CheckType> check_type(le::LibertyTimingType type);

    /// @brief The shortest way for `from`'s transition to make `to`'s, for an arc or a
    /// setup, hold, recovery, removal or non-sequential check (`from` is then the related
    /// pin, `to` the constrained one).
    ///
    /// The arc's when holds. For an arc without one, every when of the same pins' other
    /// arcs is false, if that is possible: the library's plain arc is for what they leave.
    /// Of equally short ways to a delay it is the one with the fewest transistors in
    /// parallel, the slowest, since that is what a library gives for an arc that doesn't
    /// say: B alone pulls an OAI21 down through one of A1 and A2, not both.
    /// `constants` are the scenario's, by the cell's pin index (empty for none); they hold
    /// all along. STA-SPC-010 when there is no way, which says why; a path through such an
    /// arc may be a false one.
    Result<Sensitization> sensitize(const CellLogic &logic, const le::liberty::CompiledCell &cell, const le::liberty::CompiledArc &arc, bool from_rise, bool to_rise,
                                    std::span<const Bit> constants = {});
}
