#include "search/depth_derates.hpp"

#include "util/match.hpp"

#include <algorithm>
#include <cstddef>
#include <span>

namespace sta::search
{
    namespace
    {
        // Where a value is among an axis' points: the one before it, and how far to the next.
        std::pair<std::size_t, double> place(const std::vector<double> &axis, double x)
        {
            if (axis.size() < 2 || !(x > axis.front()))
                return {0, 0};
            if (x >= axis.back())
                return {axis.size() - 1, 0};
            const auto next = std::ranges::upper_bound(axis, x);
            const std::size_t i = static_cast<std::size_t>(next - axis.begin()) - 1;
            return {i, (x - axis[i]) / (axis[i + 1] - axis[i])};
        }

        bool matches(const std::string &pattern, const std::string &library, const std::string &cell)
        {
            return util::glob_match(pattern, pattern.contains('/') ? library + "/" + cell : cell);
        }

        bool by_distance(const le::liberty::CompiledOcvDerate &derate)
        {
            for (const le::liberty::CompiledTable &t : derate.tables)
                for (std::size_t i = 0; i < t.dimensions(); ++i)
                    if (t.variable(i) == le::LibertyTableVariable::PATH_DISTANCE)
                        return true;
            return false;
        }
    }

    double DepthTable::at(const Extent &extent) const
    {
        const auto [i, x] = place(depths, extent.depth);
        const auto [j, y] = place(distances, extent.distance);
        const std::size_t columns = std::max<std::size_t>(distances.size(), 1);
        const auto row = [&](std::size_t r)
        {
            const double here = values[r * columns + j];
            return y == 0 ? here : here + y * (values[r * columns + j + 1] - here);
        };
        const double here = row(i);
        return x == 0 ? here : here + x * (row(i + 1) - here);
    }

    bool DepthTables::Choice::any() const
    {
        return library[0] || library[1] || std::ranges::any_of(std::span(&own[0][0][0], 8), [](const DepthTable *t) { return t != nullptr; });
    }

    std::uint16_t DepthTables::Choice::sources() const
    {
        unsigned out = 0;
        for (int k = 0; k < 8; ++k)
        {
            const int mm = k / 4, rf = k / 2 % 2, use = k % 2;
            const DerateSource source = own[mm][rf][use] ? DerateSource::corner : factor(mm, rf, use, {}) ? DerateSource::library : DerateSource::plain;
            out |= static_cast<unsigned>(source) << 2 * k;
        }
        return static_cast<std::uint16_t>(out);
    }

    std::optional<double> DepthTables::Choice::factor(int mm, int rf, int use, const Extent &extent) const
    {
        if (const DepthTable *t = own[mm][rf][use])
            return t->at(extent);
        if (!library[mm])
            return std::nullopt;
        return library[mm]->factor(rf == delaycalc::rise, mm == delaycalc::late, use == 0, extent.depth, extent.distance);
    }

    double DepthTables::Choice::statistical_factor(int mm, int rf, int use, const Extent &extent) const
    {
        return !statistical[mm] ? 1.0 : statistical[mm]->factor(rf == delaycalc::rise, mm == delaycalc::late, use == 0, extent.depth, extent.distance).value_or(1.0);
    }

    const std::pair<DepthTables::Choice, std::uint16_t> &DepthTables::cell(const Bound &early, const Bound &late)
    {
        const auto [it, added] = known_.try_emplace({early.cell, late.cell});
        if (!added)
            return it->second;
        Choice &out = it->second.first;
        bool named[2][2][2] = {};
        for (const int mm : {delaycalc::early, delaycalc::late})
        {
            const Bound &bound = mm == delaycalc::early ? early : late;
            if (!bound.cell || !bound.library)
                continue;
            out.library[mm] = bound.library->ocv_derate(bound.cell->ocv_derate);
            out.distance |= out.library[mm] && by_distance(*out.library[mm]);
            out.statistical[mm] = bound.library->ocv_derate(bound.cell->ocv_derate_distance);
            // One that names the cell counts over one for every cell; then the last does.
            for (const DepthTable &t : tables_)
            {
                if (t.net)
                    continue;
                const bool names = !t.cells.empty();
                if (names && !std::ranges::any_of(t.cells, [&](const std::string &p) { return matches(p, bound.library->name(), bound.cell->name); }))
                    continue;
                for (int rf : {0, 1})
                    for (int use : {0, 1})
                        if (t.applies[mm][rf][use] && (names || !named[mm][rf][use]))
                        {
                            out.own[mm][rf][use] = &t;
                            named[mm][rf][use] = names;
                        }
            }
        }
        for (const DepthTable *t : std::span(&out.own[0][0][0], 8))
            out.distance |= t && !t->distances.empty();
        it->second.second = out.sources();
        return it->second;
    }

    DepthTables::Choice DepthTables::net() const
    {
        Choice out;
        for (const DepthTable &t : tables_)
            if (t.net)
                for (int i = 0; i < 8; ++i)
                    if ((&t.applies[0][0][0])[i])
                        (&out.own[0][0][0])[i] = &t;
        for (const DepthTable *t : std::span(&out.own[0][0][0], 8))
            out.distance |= t && !t->distances.empty();
        return out;
    }

    std::vector<std::string> DepthTables::unmatched(const std::vector<const le::liberty::CompiledLibrary *> &libraries) const
    {
        std::vector<std::string> out;
        for (const DepthTable &t : tables_)
            for (const std::string &pattern : t.cells)
                if (std::ranges::find(out, pattern) == out.end() &&
                    std::ranges::none_of(libraries, [&](const le::liberty::CompiledLibrary *l)
                                         { return std::ranges::any_of(l->cells(), [&](const le::liberty::CompiledCell &c) { return matches(pattern, l->name(), c.name); }); }))
                    out.push_back(pattern);
        return out;
    }
}
