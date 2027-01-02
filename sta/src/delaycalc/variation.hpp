#pragma once
// How much cells' delays vary, for statistical timing: one standard deviation
// (sigma) per arc case, from the library's LVF table when the arc has one,
// else the corner's ratio of the delay for its cell (StaCellVariation).
// With Options::moments the library's moments (LVF mean shift, standard deviation and
// skewness) take the place of that one table where it has them.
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
        CellRatios(const std::vector<CellVariation> &variations, const std::vector<const le::liberty::CompiledLibrary *> &libraries);

        /// @brief A cell's ratios, or null when no variation gives it one.
        const Ratios *of(const le::liberty::CompiledCell *cell) const
        {
            const auto it = cells_.find(cell);
            return it == cells_.end() ? nullptr : &it->second;
        }
        /// @brief The patterns no cell matches.
        const std::vector<std::string> &unmatched() const { return unmatched_; }

    private:
        std::unordered_map<const le::liberty::CompiledCell *, Ratios> cells_;
        std::vector<std::string> unmatched_;
    };

    /// @brief How one time varies.
    struct Variation
    {
        /// @brief The standard deviation; NaN when nothing says it.
        double sigma = 0;
        /// @brief The third central moment, never more than sigma^3 either way (a skewness of 1).
        double third = 0;
        /// @brief How much later than the nominal time the mean is, whatever says the deviation.
        double shift = 0;
        /// @brief The standard deviation of the output's canonical slew, which deviates in step
        /// with the delay (arc_variation() with `transitions`).
        double slew_sigma = 0;
    };

    /// @brief How a slew varies, together with the arrival there: its variance, its covariance
    /// with the arrival, and the third central moments of the slew three times, the slew twice
    /// with the arrival, and the slew with the arrival twice. The arrival's own aren't here: what a
    /// stage adds to them depends on these alone, so arrivals still add up edge by edge.
    struct SlewVariation
    {
        double variance = 0, common = 0;
        double third = 0, slews = 0, arrivals = 0;

        bool any() const { return variance > 0; }
        bool operator==(const SlewVariation &) const = default;
    };
    /// @brief The worst of each where ways meet (early or late): for delays that grow with the
    /// input slew no way with one of the two adds more, whatever comes after.
    SlewVariation worst(const SlewVariation &a, const SlewVariation &b, int mm);

    /// @brief How much a stage's delay and output slew grow with its input slew.
    struct SlewSlopes
    {
        double delay = 0, slew = 0;
    };
    /// @brief A stage's variation with what its input slew brings, and that of its output slew.
    struct CarriedVariation
    {
        Variation delay;
        SlewVariation slew;
    };
    /// @brief `own`: the stage's at a slew that doesn't vary, whose sigma may be NaN: it counts as
    /// exact. A delay that falls with the input slew doesn't vary less for it.
    CarriedVariation carried(const Variation &own, const SlewVariation &in, const SlewSlopes &slopes);

    /// @brief Whether a library says how an arc's delay varies; `moments`: they count too.
    bool varies(const le::liberty::CompiledArc &arc, bool moments = false);
    /// @brief Whether it gives moments of it, or of a check's time.
    bool has_moments(const le::liberty::CompiledArc &arc);
    bool has_moments(const le::liberty::CompiledLibraries &libraries);
    /// @brief The libraries that say how some cell's delay varies (LVF tables).
    std::unordered_set<const le::liberty::CompiledLibrary *> with_variation(const le::liberty::CompiledLibraries &libraries, bool moments = false);

    /// @brief How the time in an arc's table of this kind varies at `args`; a sigma of NaN: the
    /// library doesn't say.
    Variation table_variation(const le::liberty::CompiledArc &arc, le::LibertyTableKind kind, bool late, const le::liberty::TableArgs &args, bool moments);

    /// @brief How the delay of one arc case whose timing is `delay` varies,
    /// looked up at the same input slew and effective capacitance; a sigma of NaN when
    /// neither the library nor `ratios` (may be null) says. `transitions`: the output slew's
    /// too, from the library's table, or by the ratio where the delay's is; 0 where neither says it.
    Variation arc_variation(const le::liberty::CompiledArc &arc, const Thresholds &thresholds, int mm, int in_rf, int out_rf, double in_slew,
                            const LoadedArcDelay &delay, const CellRatios::Ratios *ratios, bool moments, bool transitions = false);
}
