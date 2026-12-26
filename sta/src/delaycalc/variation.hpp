#pragma once
// How much cells' delays vary, for statistical timing: one standard deviation
// (sigma) per arc case, from the library's LVF table when the arc has one,
// else the corner's ratio of the delay for its cell (StaCellVariation).
// Plain values in and out: no database, no graph.

#include "delaycalc/ceff.hpp"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sta::delaycalc
{
    /// @brief One StaCellVariation of a corner.
    struct CellVariation
    {
        /// @brief Tcl globs on LIB/CELL for those with a '/', else on the
        /// cell's name; empty: every cell.
        std::vector<std::string> cells;
        bool applies[2][2] = {}; // [min_max][out_rf]
        double ratio = 0;

        bool operator==(const CellVariation &) const = default;
    };

    /// @brief What a corner's variations give each library cell. One naming
    /// the cell counts over one for every cell; of several, the largest ratio.
    class CellRatios
    {
    public:
        struct Ratios
        {
            double v[2][2]; // [min_max][out_rf], NaN: none given
        };

        CellRatios() = default;
        CellRatios(const std::vector<CellVariation> &variations, const std::vector<const liberty::CompiledLibrary *> &libraries);

        /// @brief A cell's ratios, or null when no variation gives it one.
        const Ratios *of(const liberty::CompiledCell *cell) const
        {
            const auto it = cells_.find(cell);
            return it == cells_.end() ? nullptr : &it->second;
        }
        /// @brief The patterns no cell matches.
        const std::vector<std::string> &unmatched() const { return unmatched_; }

    private:
        std::unordered_map<const liberty::CompiledCell *, Ratios> cells_;
        std::vector<std::string> unmatched_;
    };

    /// @brief Whether a library says how an arc's delay varies.
    bool varies(const liberty::CompiledArc &arc);
    /// @brief The libraries that say how some cell's delay varies (LVF tables).
    std::unordered_set<const liberty::CompiledLibrary *> with_variation(const liberty::CompiledLibraries &libraries);

    /// @brief The standard deviation of one arc case whose timing is `delay`,
    /// looked up at the same input slew and effective capacitance; NaN when
    /// neither the library nor `ratios` (may be null) says.
    double arc_sigma(const liberty::CompiledArc &arc, const Thresholds &thresholds, int mm, int in_rf, int out_rf, double in_slew,
                     const LoadedArcDelay &delay, const CellRatios::Ratios *ratios);
}
