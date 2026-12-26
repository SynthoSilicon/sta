#include "delaycalc/variation.hpp"

#include "util/match.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sta::delaycalc
{
    namespace
    {
        constexpr double none = std::numeric_limits<double>::quiet_NaN();

        void raise(CellRatios::Ratios &into, const CellVariation &from)
        {
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    if (from.applies[mm][rf] && !(into.v[mm][rf] >= from.ratio))
                        into.v[mm][rf] = from.ratio;
        }
    }

    CellRatios::CellRatios(const std::vector<CellVariation> &variations, const std::vector<const liberty::CompiledLibrary *> &libraries)
    {
        if (variations.empty())
            return;
        Ratios every{{{none, none}, {none, none}}};
        for (const CellVariation &variation : variations)
            if (variation.cells.empty())
                raise(every, variation);
        struct Named
        {
            const std::string &pattern;
            const CellVariation &variation;
            bool matched = false;
        };
        std::vector<Named> named;
        for (const CellVariation &variation : variations)
            for (const std::string &pattern : variation.cells)
                named.push_back({pattern, variation});
        for (const liberty::CompiledLibrary *library : libraries)
            for (const liberty::CompiledCell &cell : library->cells())
            {
                const std::string full = library->name() + "/" + cell.name;
                Ratios own{{{none, none}, {none, none}}};
                for (Named &n : named)
                    if (util::glob_match(n.pattern, n.pattern.contains('/') ? full : cell.name))
                    {
                        n.matched = true;
                        raise(own, n.variation);
                    }
                bool any = false;
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                    {
                        double &ratio = own.v[mm][rf];
                        if (ratio != ratio)
                            ratio = every.v[mm][rf];
                        any |= ratio == ratio;
                    }
                if (any)
                    cells_.emplace(&cell, own);
            }
        for (const Named &n : named)
            if (!n.matched && std::ranges::find(unmatched_, n.pattern) == unmatched_.end())
                unmatched_.push_back(n.pattern);
    }

    bool varies(const liberty::CompiledArc &arc)
    {
        using Kind = le::LibertyTableKind;
        for (const Kind kind : {Kind::CELL_RISE, Kind::CELL_FALL})
            for (const bool late : {false, true})
                if (arc.variation(kind, le::LibertyTableStatistic::SIGMA, late))
                    return true;
        return false;
    }

    std::unordered_set<const liberty::CompiledLibrary *> with_variation(const liberty::CompiledLibraries &libraries)
    {
        std::unordered_set<const liberty::CompiledLibrary *> out;
        for (const auto &library : libraries.libraries())
            if (std::ranges::any_of(library->cells(), [&](const liberty::CompiledCell &cell) { return std::ranges::any_of(cell.arcs, varies); }))
                out.insert(&*library);
        return out;
    }

    double arc_sigma(const liberty::CompiledArc &arc, const Thresholds &thresholds, int mm, int in_rf, int out_rf, double in_slew,
                     const LoadedArcDelay &delay, const CellRatios::Ratios *ratios)
    {
        using Kind = le::LibertyTableKind;
        if (const liberty::CompiledTable *table =
                arc.variation(out_rf == rise ? Kind::CELL_RISE : Kind::CELL_FALL, le::LibertyTableStatistic::SIGMA, mm == late))
        {
            // (Extrapolated past its table, it could come out negative.)
            return std::max(0.0, lookup(*table, {.input_transition = thresholds.to_table(in_slew, in_rf), .output_load = delay.ceff_delay}).value);
        }
        return ratios ? ratios->v[mm][out_rf] * std::abs(delay.delay) : none;
    }
}
