#pragma once
// A library cell at a voltage between two libraries' (plan §5.11.4), as a cell with tables of
// its own, so that whatever reads a cell times it. A table of it has the points of both
// libraries' tables, and at each what their lookups there give in between: by the linear
// method that is the same as interpolating each lookup, by the logarithmic one it is between
// the points only close to it. How far a lookup is outside a table is of the wider of the two.
// Plain values in and out: no database, no graph.

#include "delaycalc/current_source.hpp"
#include "util/error.hpp"

#include <le/liberty.hpp>

#include <le/extension.hpp>

#include <array>
#include <compare>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sta::delaycalc
{
    /// @brief Two libraries, and where between them.
    struct VoltagePlace
    {
        const le::liberty::CompiledLibrary *below = nullptr, *above = nullptr;
        double volts = 0, volts_below = 0, volts_above = 0;
        /// @brief Of delays and transition times; everything else is linear.
        le::StaVoltageMethod method{};
        /// @brief What delays and transition times get on top, as a fraction of their size: more
        /// than 0 for late analysis, less for early.
        double margin = 0;
        auto operator<=>(const VoltagePlace &) const = default;
    };

    class InterpolatedCell
    {
    public:
        /// @brief STA-UPF-021 when the libraries' cells of this name aren't alike: they have other
        /// pins, arcs or tables, or are measured between other thresholds.
        static Result<std::shared_ptr<const InterpolatedCell>> make(const std::string &name, const VoltagePlace &place);

        /// @brief It has the ids of the cell below, the power pins' voltages of the place, and no CCS
        /// noise stages: their currents belong to one voltage. Limits are the stricter of the two.
        const le::liberty::CompiledCell &cell() const { return cell_; }
        const VoltagePlace &place() const { return place_; }
        const le::liberty::CompiledCell &below() const { return *below_; }
        const le::liberty::CompiledCell &above() const { return *above_; }
        /// @brief As CurrentTables::find(); null too for an arc that isn't its own.
        const CurrentTable *currents(const le::liberty::CompiledArc &arc, int out_rf) const;

    private:
        friend class InterpolatedCells;
        using Currents = std::array<std::optional<CurrentTable>, 2>; // [out_rf]
        VoltagePlace place_;
        const le::liberty::CompiledCell *below_ = nullptr, *above_ = nullptr;
        le::liberty::CompiledCell cell_;
        std::vector<Currents> currents_; // by arc
    };

    /// @brief Those that one binding of a design's cells has, which it keeps.
    class InterpolatedCells
    {
    public:
        void add(std::shared_ptr<const InterpolatedCell> cell);
        bool empty() const { return cells_.empty(); }

        /// @brief The one whose cell() this is, or null: it is a library's.
        const InterpolatedCell *find(const le::liberty::CompiledCell *cell) const
        {
            const auto it = cells_.find(cell);
            return it == cells_.end() ? nullptr : it->second.get();
        }
        /// @brief As CurrentTables::find().
        const CurrentTable *currents(const le::liberty::CompiledArc &arc, int out_rf) const
        {
            const auto it = arcs_.find(&arc);
            return it != arcs_.end() && (*it->second)[out_rf] ? &*(*it->second)[out_rf] : nullptr;
        }

    private:
        std::unordered_map<const le::liberty::CompiledCell *, std::shared_ptr<const InterpolatedCell>> cells_;
        std::unordered_map<const le::liberty::CompiledArc *, const InterpolatedCell::Currents *> arcs_; // those with currents
    };
}
