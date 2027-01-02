#pragma once
// NLDM table lookups for delay calculation (plan §5.7.2, STA-050): a
// library's delay and slew thresholds, canonical slews, lookups that say how
// far they extrapolated, and one cell arc's delay and slew at a lumped load.
// Plain values in and out: no database, no graph.

#include <le/liberty.hpp>

#include <optional>
#include <span>
#include <vector>

namespace sta::delaycalc
{
    /// @brief Transitions and analyses, as array indices.
    enum RiseFall : int
    {
        rise = 0,
        fall = 1,
    };
    enum MinMax : int
    {
        early = 0, ///< min
        late = 1,  ///< max
    };

    /// @brief A library's thresholds, as fractions of the supply, per rise
    /// and fall, and its slew derate.
    struct Thresholds
    {
        double input[2] = {0.5, 0.5};
        double output[2] = {0.5, 0.5};
        double lower[2] = {0.2, 0.2};
        double upper[2] = {0.8, 0.8};
        double derate = 1.0;
        /// @brief The conversion factors, from the values above (derive()).
        double canonical_factor[2] = {1.0 / 0.6, 1.0 / 0.6};
        double table_factor[2] = {0.6, 0.6};

        /// @brief A library's, derived; Liberty's defaults for none.
        static Thresholds of(const le::liberty::CompiledLibrary *library);
        /// @brief Works the conversion factors out again after the thresholds
        /// or derate were changed.
        void derive()
        {
            for (int rf : {0, 1})
            {
                canonical_factor[rf] = derate / (upper[rf] - lower[rf]);
                table_factor[rf] = (upper[rf] - lower[rf]) / derate;
            }
        }

        /// @brief A table transition (measured between this library's slew
        /// thresholds, scaled by its derate) as a canonical slew: the time of
        /// the equivalent full 0-to-1 ramp, `T·d/(h−l)`.
        double to_canonical(double table, int rf) const { return table * canonical_factor[rf]; }
        /// @brief The inverse: a canonical slew in this library's table terms.
        double to_table(double canonical, int rf) const { return canonical * table_factor[rf]; }
    };

    /// @brief Whether two libraries' thresholds and derates are the same.
    bool alike(const Thresholds &a, const Thresholds &b);
    /// @brief The points of two tables' axes for the same variable, in order; of one alone when the
    /// other's table doesn't depend on it. Those closer than a millionth of the whole are one.
    std::vector<double> both_axes(std::span<const double> a, std::span<const double> b);

    /// @brief A table value and how far outside its axes the lookup was: the
    /// largest distance beyond an axis's ends, as a fraction of its span (0
    /// inside the table; a 1-entry axis is constant and never extrapolates).
    struct Lookup
    {
        double value = 0;
        double beyond = 0;
    };

    Lookup lookup(const le::liberty::CompiledTable &table, const le::liberty::TableArgs &args);
    /// @brief The one of `args` a table variable names (0 for one delay
    /// calculation has no value for).
    double table_argument(le::LibertyTableVariable variable, const le::liberty::TableArgs &args);

    /// @brief Which (input transition, output transition) pairs an arc
    /// has: by its timing_sense, restricted by its timing_type (rising_edge:
    /// rising input; combinational_rise, preset: rising output; and so on; the
    /// sense of a three-state enable or disable is that of the input alone),
    /// and only where its delay table for that output exists.
    struct Transitions
    {
        bool has[2][2] = {}; // [in_rf][out_rf]
    };
    Transitions transitions(const le::liberty::CompiledArc &arc);

    /// @brief Whether an arc's timing type is a three-state enable or disable.
    bool is_three_state(le::LibertyTimingType type);

    /// @brief One arc's delay and output slew (canonical) for one output
    /// transition, at a lumped load.
    struct ArcDelay
    {
        double delay = 0;
        double slew = 0;
        /// @brief How far its lookups extrapolated (Lookup::beyond, the larger).
        double beyond = 0;
    };

    /// @brief `delay = table(S_in, C)`, `slew = table(S_in, C)`: the input
    /// slew (canonical) converted to the arc library's terms for `in_rf`, the
    /// output slew back to canonical for `out_rf`. Empty when the arc has no
    /// delay table for `out_rf`; with no transition table, the slew is 0.
    std::optional<ArcDelay> arc_delay(const le::liberty::CompiledArc &arc, const Thresholds &thresholds, int in_rf, int out_rf,
                                      double in_slew, double load);
}
