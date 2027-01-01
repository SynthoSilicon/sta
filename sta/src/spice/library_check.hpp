#pragma once
// SPICE decks of library cells on their own (plan §5.16.9): each arc and check at points of
// its own tables, to compare a library with the transistors it was made from. No design,
// corner or timing is needed.

#include <le/liberty.hpp>
#include "spice/cell_netlists.hpp"
#include "spice/deck_set.hpp"
#include "spice/setup.hpp"
#include "util/match.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <span>
#include <utility>
#include <vector>

namespace sta::spice
{
    /// @brief Which points of a table.
    enum class TablePoints
    {
        corners,  ///< the first and last of each index
        diagonal, ///< those, and from the first of both indexes to the last of both
        all,
    };
    /// @brief Their places in a table of so many rows and columns (1 or more), without repeats.
    std::vector<std::pair<std::size_t, std::size_t>> table_points(std::size_t rows, std::size_t columns, TablePoints which);

    struct LibraryDecks
    {
        TablePoints points = TablePoints::corners;
        bool arcs = true;   ///< delays and transition times
        bool checks = true; ///< setup, hold, recovery, removal and non-sequential times
        /// @brief The cells, by name; one that fits any.
        std::vector<util::Pattern> cells;
    };

    /// @brief Where a cell is simulated between the voltages of two libraries: values are then
    /// compared with what the two interpolate to.
    struct Between
    {
        /// @brief The one with the higher voltage.
        const le::liberty::CompiledLibrary &above;
        double volts_below = 0, volts_above = 0, volts = 0;
    };

    /// @brief The decks of a library's cells, one PathDecks for each cell that has an arc or a
    /// check wanted. They are named `<cell>_<n>_arc` or `<cell>_<n>_constraint`, counted from
    /// `first`, which goes on. `setup` is library_setup()'s. The supplies have the library's own
    /// voltages. An arc that can't be simulated has one entry that says why, as has a cell
    /// without a netlist. The output of a check's cell has the smallest load of the cell's
    /// delay tables. With `between`, `library` is the one of the lower voltage, and `setup` has
    /// the voltages between; the points are those of its tables.
    std::vector<PathDecks> library_decks(const le::Root &root, const Setup &setup, const CellNetlists &netlists, const le::liberty::CompiledLibrary &library,
                                         const LibraryDecks &wanted, int &first, const Between *between = nullptr);
}
