#pragma once
// Cell delays from a library's output currents (CCS, plan §5.7.5): a cell
// output as a current source charging its load. Each current waveform of a
// library is kept as the times by which it has given each fraction of its
// charge. On one capacitance those are the times the voltage passes the
// same fractions, so between a table's slews and loads they interpolate as a
// delay table's values do.

#include "delaycalc/ceff.hpp"
#include "delaycalc/wave.hpp"
#include "util/parallel.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace sta::delaycalc
{
    /// @brief An arc's output currents for one output transition.
    class CurrentTable
    {
    public:
        /// @brief None when a waveform is missing, or isn't one of a transition to `out_rf`:
        /// its times go back, or its charge has the wrong sign.
        static std::optional<CurrentTable> of(const le::liberty::CompiledTable &table, int out_rf);
        /// @brief One with the slews and loads of both, and at each `time(one's, the other's)` for each
        /// fraction, but never one before the last.
        static CurrentTable combined(const CurrentTable &a, const CurrentTable &b, const std::function<double(double, double)> &time);

        /// @brief When the output passes each fraction, after the input passes its delay threshold.
        /// `slew`: as in the library's tables. Extrapolated past the table's ends.
        WaveTimes times(double slew, double load) const;
        /// @brief How far outside its slews and loads that is (Lookup::beyond).
        double beyond(double slew, double load) const;

        /// @brief The table at one slew. Doesn't keep the table.
        class Row
        {
        public:
            Row(const CurrentTable &table, double slew);
            /// @brief When the output passes wave_fractions[k] with this load.
            double time(std::size_t k, double load) const;
            /// @brief The load between `low` and `high` whose output passes it at `time`, or comes nearest:
            /// found from `load`, which is kept when it does, or when more load wouldn't be later.
            double load_passing(std::size_t k, double time, double load, double low, double high) const;

        private:
            double at(std::size_t k, std::size_t load) const { return low_[load][k] * (1 - share_) + high_[load][k] * share_; }
            const CurrentTable &table_;
            const std::array<float, wave_points> *low_, *high_;
            double share_;
        };

    private:
        std::vector<double> slews_, loads_;
        std::vector<std::array<float, wave_points>> times_; // by slew, then load
    };

    /// @brief The current tables of every arc of some libraries.
    class CurrentTables
    {
    public:
        static std::shared_ptr<const CurrentTables> of(const le::liberty::CompiledLibraries &libraries, util::Executor *executor);

        bool empty() const { return arcs_.empty(); }
        /// @brief An arc's, or null: it has no currents for this transition that can be used.
        const CurrentTable *find(const le::liberty::CompiledArc &arc, int out_rf) const
        {
            const auto it = arcs_.find(&arc);
            return it != arcs_.end() && it->second[out_rf] ? &*it->second[out_rf] : nullptr;
        }

    private:
        std::unordered_map<const le::liberty::CompiledArc *, std::array<std::optional<CurrentTable>, 2>> arcs_;
    };

    /// @brief One arc's timing into an RC load, from its currents. The load is `before` until the
    /// output passes its delay threshold, and `after` from then on: receivers' capacitances change
    /// as they switch. Its voltage is followed from one of wave_fractions to the next: the current
    /// there is that of the library's output that is at the same voltage at the same time. `wave`: gets
    /// the output's waveform.
    LoadedArcDelay arc_delay(const CurrentTable &currents, const Thresholds &thresholds, int in_rf, int out_rf, double in_slew,
                             const parasitics::PiModel &before, const parasitics::PiModel &after, Wave *wave);

    /// @brief A pi model with `more` in the capacitances behind its admittance (Admittance's terms).
    parasitics::PiModel with_more(const parasitics::PiModel &load, const parasitics::Admittance &more);
}
