#pragma once
// How to make a row of cells switch one after another (plan §5.16.3): each cell's own
// way to switch (sensitize()) put together, so that one source at the front drives them
// all.

#include "spice/cell_logic.hpp"
#include "spice/sensitize.hpp"
#include "util/error.hpp"

#include <span>
#include <string>
#include <vector>

namespace sta::spice
{
    /// @brief One cell's arc in the row: its from pin is driven by the cell before.
    struct Link
    {
        const CellLogic *logic = nullptr;
        int from_pin = -1;
        int to_pin = -1;
        bool from_rise = false;
        bool to_rise = false;
        Sensitization way;
        /// @brief The instance, for messages.
        std::string name;
    };

    /// @brief Whether the output goes up and down with the from pin, the other inputs
    /// staying as they start, however often it changes from its level `start`. Then a
    /// source can make any changes through the cell; through a register it can't.
    bool follows(const Link &link, bool start);

    /// @brief A change of the source (`link` -1), or of another input of a cell.
    struct Phase
    {
        int link = -1;
        int pin = -1;
        bool rise = false;
        bool operator==(const Phase &) const = default;
    };

    struct Chain
    {
        /// @brief The source's first level.
        bool start = false;
        /// @brief One at a time, each once everything has settled. The last is the
        /// source's, and the one measured.
        std::vector<Phase> phases;
    };

    /// @brief `rise`: the source's measured change. STA-SPC-011 when the cells can't
    /// be got ready together, such as two that each need the source to change
    /// differently before; checked by going through it with their logic.
    Result<Chain> chain(std::span<const Link> links, bool rise);
}
