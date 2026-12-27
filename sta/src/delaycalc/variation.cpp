#include "delaycalc/variation.hpp"

#include "util/match.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace sta::delaycalc
{
    namespace
    {
        using Kind = le::LibertyTableKind;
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

    bool varies(const liberty::CompiledArc &arc, bool moments)
    {
        using enum le::LibertyTableStatistic;
        for (const Kind kind : {Kind::CELL_RISE, Kind::CELL_FALL})
            for (const bool late : {false, true})
                if (arc.variation(kind, SIGMA, late) || (moments && arc.variation(kind, STD_DEV, late)))
                    return true;
        return false;
    }

    bool has_moments(const liberty::CompiledArc &arc)
    {
        using enum le::LibertyTableStatistic;
        for (const Kind kind : {Kind::CELL_RISE, Kind::CELL_FALL, Kind::RISE_CONSTRAINT, Kind::FALL_CONSTRAINT})
            for (const bool late : {false, true})
                for (const auto statistic : {MEAN_SHIFT, STD_DEV, SKEWNESS})
                    if (arc.variation(kind, statistic, late))
                        return true;
        return false;
    }

    bool has_moments(const liberty::CompiledLibraries &libraries)
    {
        return std::ranges::any_of(libraries.libraries(), [](const auto &library)
                                   { return std::ranges::any_of(library->cells(), [](const liberty::CompiledCell &cell)
                                                                { return std::ranges::any_of(cell.arcs, [](const liberty::CompiledArc &arc) { return has_moments(arc); }); }); });
    }

    std::unordered_set<const liberty::CompiledLibrary *> with_variation(const liberty::CompiledLibraries &libraries, bool moments)
    {
        std::unordered_set<const liberty::CompiledLibrary *> out;
        for (const auto &library : libraries.libraries())
            if (std::ranges::any_of(library->cells(), [&](const liberty::CompiledCell &cell)
                                    { return std::ranges::any_of(cell.arcs, [&](const liberty::CompiledArc &arc) { return varies(arc, moments); }); }))
                out.insert(&*library);
        return out;
    }

    Variation table_variation(const liberty::CompiledArc &arc, Kind kind, bool late, const liberty::TableArgs &args, bool moments)
    {
        using enum le::LibertyTableStatistic;
        const auto at = [&](le::LibertyTableStatistic statistic) -> std::optional<double>
        {
            const liberty::CompiledTable *table = arc.variation(kind, statistic, late);
            return table ? std::optional(lookup(*table, args).value) : std::nullopt;
        };
        std::optional<double> sigma = moments ? at(STD_DEV) : std::nullopt;
        if (!sigma)
            sigma = at(SIGMA);
        Variation out{.sigma = none, .shift = moments ? at(MEAN_SHIFT).value_or(0.0) : 0.0};
        if (!sigma)
            return out;
        // (Extrapolated past its table, it could come out negative.)
        out.sigma = std::max(0.0, *sigma);
        if (moments)
        {
            // (The library's skewness is the cube root of the third moment.)
            const double skewness = std::clamp(at(SKEWNESS).value_or(0.0), -out.sigma, out.sigma);
            out.third = skewness * skewness * skewness;
        }
        return out;
    }

    Variation arc_variation(const liberty::CompiledArc &arc, const Thresholds &thresholds, int mm, int in_rf, int out_rf, double in_slew,
                            const LoadedArcDelay &delay, const CellRatios::Ratios *ratios, bool moments)
    {
        Variation out = table_variation(arc, out_rf == rise ? Kind::CELL_RISE : Kind::CELL_FALL, mm == late,
                                        {.input_transition = thresholds.to_table(in_slew, in_rf), .output_load = delay.ceff_delay}, moments);
        if (out.sigma != out.sigma && ratios)
            out.sigma = ratios->v[mm][out_rf] * std::abs(delay.delay);
        return out;
    }
}
