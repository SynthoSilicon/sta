#pragma once
// Derates that depend on how many cells a path goes through and how far apart
// they are (plan §5.9.2, STA-111): the corner's own tables (StaDepthDerate), and its
// libraries' ocv_derate groups for the cells those say nothing of. And for statistical timing what
// the libraries' distance groups multiply cells' delays and their deviations by (plan §5.9.3).
// Plain values in and out: no database, no graph.

#include "search/path_extents.hpp"

#include <le/liberty.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sta::search
{
    /// @brief One StaDepthDerate of a corner.
    struct DepthTable
    {
        /// @brief Tcl globs on LIB/CELL for those with a '/', else on the
        /// cell's name; empty: every cell.
        std::vector<std::string> cells;
        bool net = false;
        bool applies[2][2][2] = {}; // [early/late][transition][PathUse]
        /// @brief Ascending; an empty one has no part in it. Distances in metres.
        std::vector<double> depths, distances;
        /// @brief For each depth, one for each distance.
        std::vector<double> values;

        /// @brief Linear between the points, and the nearest one's outside them.
        double at(const Extent &extent) const;
        bool operator==(const DepthTable &) const = default;
    };

    /// @brief What depth derates are worked out from, but for what every derate is.
    struct DepthOptions
    {
        bool on = false;
        /// @brief Timing is statistical, and some of the corner's libraries have distance tables for
        /// it. Never together with `on`.
        bool statistical = false;
        bool used() const { return on || statistical; }
        /// @brief In metres (aocv_default_distance).
        double default_distance = 0;
        std::vector<DepthTable> tables;
        /// @brief The corner's libraries, for names that match nothing in them.
        std::vector<const le::liberty::CompiledLibrary *> libraries;
        bool operator==(const DepthOptions &) const = default;
    };

    /// @brief Where a cell's derate is from, before guardbands and increments.
    enum class DerateSource : std::uint8_t
    {
        plain,   ///< set_timing_derate, or 1
        library, ///< its library's ocv_derate group
        corner,  ///< a StaDepthDerate
    };

    class DepthTables
    {
    public:
        explicit DepthTables(const std::vector<DepthTable> &tables) : tables_(tables) {}

        /// @brief The tables of a leaf with these cells early and late, or of a net.
        struct Choice
        {
            const DepthTable *own[2][2][2] = {}; // [early/late][transition][PathUse]
            const le::liberty::CompiledOcvDerate *library[2] = {};
            bool distance = false; // one of them depends on it
            /// @brief Those for statistical timing (ocv_derate_distance_group). They have no part in the rest here.
            const le::liberty::CompiledOcvDerate *statistical[2] = {};

            bool any() const;
            /// @brief A DerateSource for each case in turn, two bits each, the last case highest.
            std::uint16_t sources() const;
            std::optional<double> factor(int mm, int rf, int use, const Extent &extent) const;
            /// @brief What `statistical` multiplies by; 1 without a table for the case.
            double statistical_factor(int mm, int rf, int use, const Extent &extent) const;
        };
        struct Bound
        {
            const le::liberty::CompiledCell *cell = nullptr;
            const le::liberty::CompiledLibrary *library = nullptr;
        };
        /// @brief With the choice's sources().
        const std::pair<Choice, std::uint16_t> &cell(const Bound &early, const Bound &late);
        Choice net() const;
        /// @brief Names no cell of the libraries matches.
        std::vector<std::string> unmatched(const std::vector<const le::liberty::CompiledLibrary *> &libraries) const;

    private:
        const std::vector<DepthTable> &tables_;
        std::map<std::pair<const le::liberty::CompiledCell *, const le::liberty::CompiledCell *>, std::pair<Choice, std::uint16_t>> known_;
    };
}
