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

    CellRatios::CellRatios(const std::vector<CellVariation> &variations, const std::vector<const le::liberty::CompiledLibrary *> &libraries)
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
        for (const le::liberty::CompiledLibrary *library : libraries)
            for (const le::liberty::CompiledCell &cell : library->cells())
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

    bool varies(const le::liberty::CompiledArc &arc, bool moments)
    {
        using enum le::LibertyTableStatistic;
        for (const Kind kind : {Kind::CELL_RISE, Kind::CELL_FALL})
            for (const bool late : {false, true})
                if (arc.variation(kind, SIGMA, late) || (moments && arc.variation(kind, STD_DEV, late)))
                    return true;
        return false;
    }

    bool has_moments(const le::liberty::CompiledArc &arc)
    {
        using enum le::LibertyTableStatistic;
        for (const Kind kind : {Kind::CELL_RISE, Kind::CELL_FALL, Kind::RISE_CONSTRAINT, Kind::FALL_CONSTRAINT})
            for (const bool late : {false, true})
                for (const auto statistic : {MEAN_SHIFT, STD_DEV, SKEWNESS})
                    if (arc.variation(kind, statistic, late))
                        return true;
        return false;
    }

    bool has_moments(const le::liberty::CompiledLibraries &libraries)
    {
        return std::ranges::any_of(libraries.libraries(), [](const auto &library)
                                   { return std::ranges::any_of(library->cells(), [](const le::liberty::CompiledCell &cell)
                                                                { return std::ranges::any_of(cell.arcs, [](const le::liberty::CompiledArc &arc) { return has_moments(arc); }); }); });
    }

    std::unordered_set<const le::liberty::CompiledLibrary *> with_variation(const le::liberty::CompiledLibraries &libraries, bool moments)
    {
        std::unordered_set<const le::liberty::CompiledLibrary *> out;
        for (const auto &library : libraries.libraries())
            if (std::ranges::any_of(library->cells(), [&](const le::liberty::CompiledCell &cell)
                                    { return std::ranges::any_of(cell.arcs, [&](const le::liberty::CompiledArc &arc) { return varies(arc, moments); }); }))
                out.insert(&*library);
        return out;
    }

    Variation table_variation(const le::liberty::CompiledArc &arc, Kind kind, bool late, const le::liberty::TableArgs &args, bool moments)
    {
        using enum le::LibertyTableStatistic;
        const auto at = [&](le::LibertyTableStatistic statistic) -> std::optional<double>
        {
            const le::liberty::CompiledTable *table = arc.variation(kind, statistic, late);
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

    Variation arc_variation(const le::liberty::CompiledArc &arc, const Thresholds &thresholds, int mm, int in_rf, int out_rf, double in_slew,
                            const LoadedArcDelay &delay, const CellRatios::Ratios *ratios, bool moments, bool transitions)
    {
        Variation out = table_variation(arc, out_rf == rise ? Kind::CELL_RISE : Kind::CELL_FALL, mm == late,
                                        {.input_transition = thresholds.to_table(in_slew, in_rf), .output_load = delay.ceff_delay}, moments);
        const bool by_ratio = out.sigma != out.sigma && ratios;
        if (by_ratio)
            out.sigma = ratios->v[mm][out_rf] * std::abs(delay.delay);
        if (!transitions || out.sigma != out.sigma)
            return out;
        if (by_ratio)
            out.slew_sigma = ratios->v[mm][out_rf] * delay.slew;
        else if (const double sigma = table_variation(arc, out_rf == rise ? Kind::RISE_TRANSITION : Kind::FALL_TRANSITION, mm == late,
                                                      {.input_transition = thresholds.to_table(in_slew, in_rf), .output_load = delay.ceff_slew}, moments)
                                          .sigma;
                 sigma == sigma)
            out.slew_sigma = thresholds.to_canonical(sigma, out_rf);
        return out;
    }

    SlewVariation worst(const SlewVariation &a, const SlewVariation &b, int mm)
    {
        const auto longer = [mm](double x, double y) { return mm == late ? std::max(x, y) : std::min(x, y); };
        return {std::max(a.variance, b.variance), std::max(a.common, b.common), longer(a.third, b.third), longer(a.slews, b.slews), longer(a.arrivals, b.arrivals)};
    }

    CarriedVariation carried(const Variation &own, const SlewVariation &in, const SlewSlopes &slopes)
    {
        // With A and S the arrival's and the input slew's deviations, the arrival after the stage deviates by
        // A + g S + d and the slew there by m S + s, where the stage's own d and s are in step and independent of A and S.
        const double d = own.sigma == own.sigma ? own.sigma : 0, s = own.slew_sigma;
        const double g = std::max(0.0, slopes.delay), m = std::max(0.0, slopes.slew);
        CarriedVariation out{.delay = own, .slew = {}};
        out.delay.sigma = d;
        if (const double more = 2 * g * in.common + g * g * in.variance; more > 0)
        {
            const double variance = d * d + more, most = variance * std::sqrt(variance);
            out.delay.sigma = std::sqrt(variance);
            out.delay.third = std::clamp(own.third + 3 * g * in.arrivals + 3 * g * g * in.slews + g * g * g * in.third, -most, most);
        }
        const double skewness = d > 0 ? own.third / (d * d * d) : 0;
        out.slew = {.variance = m * m * in.variance + s * s,
                    .common = m * (in.common + g * in.variance) + d * s,
                    .third = m * m * m * in.third + s * s * s * skewness,
                    .slews = m * m * (in.slews + g * in.third) + d * s * s * skewness,
                    .arrivals = m * (in.arrivals + 2 * g * in.slews + g * g * in.third) + d * d * s * skewness};
        return out;
    }
}
