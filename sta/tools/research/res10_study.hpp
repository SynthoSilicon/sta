#pragma once
// RES-10: the crosstalk of the listed paths' nets worked out again in other ways. It needs the engine's
// insides, and isn't built with sta: to run it, copy it into src/si and add to src/report/paths.cpp, before the
// loop over find_paths() in the report of sta_paths,
//
//   si::res10(engine, view, scenario.id, search::find_paths(slacks, q, &engine.executor(), &engine.messages()));
//
// build, and run res10_paths.tcl. It prints lines that start with PATHS.

#include "engine/engine.hpp"
#include "search/paths.hpp"
#include "si/crosstalk.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>

namespace sta::si
{
    class Res10 : public CrosstalkCalculator
    {
    public:
        using CrosstalkCalculator::CrosstalkCalculator;
        enum Way { base, path_window, related, both, path_related, ways };
        struct Sum
        {
            double delay[ways] = {};
            double later = 0, most_later = 0, over_ps = 0; // what an earlier start than the path's own could end later by
            std::size_t tried = 0, edges = 0, aggressors = 0, same_source = 0, clocks = 0, pairs = 0;
            double half[2] = {}, tenth[2] = {}; // all neighbours, the small ones combined by chance; [path window]
        };

        // Back over buffers and inverters: the net it comes from, and whether that is upside down.
        std::pair<netlist::Index, bool> source(netlist::Index net) const
        {
            bool inverted = false;
            for (int i = 0; i < 100; ++i)
            {
                netlist::Index driver = netlist::none;
                for (const netlist::Index pin : n_.nets()[net].pins)
                    if (n_.pins()[pin].drives())
                    {
                        if (driver != netlist::none)
                            return {net, inverted};
                        driver = pin;
                    }
                if (driver == netlist::none || n_.pins()[driver].is_port())
                    return {net, inverted};
                graph::EdgeId only = graph::none;
                int count = 0;
                graph_.for_each_in(graph_.vertex(driver, true), [&](graph::EdgeId e) { only = e, ++count; });
                if (count != 1)
                    return {net, inverted};
                const graph::VertexId in = graph_.edges()[only].from;
                bool same = false, other = false;
                for (int a : {0, 1})
                {
                    same |= delays_.edge(only).has(late, a, a);
                    other |= delays_.edge(only).has(late, a, 1 - a);
                }
                const netlist::Index before = n_.pins()[graph_.vertices()[in].pin].net;
                if (same == other || before == netlist::none || is_clocked(only))
                    return {net, inverted};
                inverted ^= other;
                net = before;
            }
            return {net, inverted};
        }
        bool is_clocked(graph::EdgeId e) const
        {
            // A register's output changes with its clock, not with its data: only one transition of the input does it.
            int from = 0;
            for (int a : {0, 1})
                from += delays_.edge(e).has(late, a, 0) || delays_.edge(e).has(late, a, 1);
            return from != 2;
        }

        static constexpr int late = delaycalc::late;

        void edge(Sum &sum, graph::EdgeId edge, int rf, const search::Tag &launch, double arrival, bool small, double min_share, int most) const
        {
            const auto detail = this->detail(edge, late, rf);
            if (!detail || detail->aggressors.empty())
                return;
            const graph::VertexId driver = graph_.edges()[edge].from;
            const netlist::Index pin = graph_.vertices()[driver].pin, net = n_.pins()[pin].net;
            const auto &th = delays_.thresholds(late, n_.pins()[pin].instance);
            const double ramp = delays_.slew(driver, late, rf);
            Switching here;
            if (launch.clock >= 0 && !windows_.switching(net, rf).any_time)
            {
                const double t = arrival - delaycalc::progress(th.output[rf], rf) * ramp;
                here.ranges.push_back({launch.clock, launch.edge, t, t});
            }
            else
                here.any_time = true;
            const auto strength = delaycalc_driver(ramp, th, rf);
            const netlist::Index to = n_.pins()[graph_.vertices()[graph_.edges()[edge].to].pin].instance;
            const VictimTransition victim{.wire = delays_.wire_model(edge, late, rf), .ramp = ramp, .tau = detail->driver_ohms * detail->victim_farads, .driver = strength,
                                          .at = delaycalc::load_fractions(delays_.thresholds(late, to), rf)};
            const auto &all = detail->aggressors;
            std::vector<std::vector<SwitchingWindow>> own(all.size());
            std::vector<bool> out(all.size(), false);
            const auto [source_net, inverted] = source(net);
            std::map<std::pair<netlist::Index, bool>, double> by_source;
            for (std::size_t i = 0; i < all.size(); ++i)
            {
                const netlist::Index other = all[i].from.net;
                if (other == netlist::none)
                {
                    own[i] = all[i].windows;
                    continue;
                }
                own[i] = windows_.between(here, windows_.switching(other, 1 - rf));
                const auto [s, inv] = source(other);
                if (s == source_net && inv == inverted)
                    out[i] = true;
                else
                    by_source[{s, inv}] += all[i].from.farads;
                sum.clocks += !network().at(graph_.vertex(first_driver(other), true)).empty();
            }
            sum.same_source += static_cast<std::size_t>(std::ranges::count(out, true));
            // Two neighbours that are always opposite can't both switch against the net: the smaller goes.
            for (std::size_t i = 0; i < all.size(); ++i)
                if (all[i].from.net != netlist::none && !out[i])
                {
                    const auto [s, inv] = source(all[i].from.net);
                    const auto it = by_source.find({s, !inv});
                    if (it != by_source.end() && (it->second > by_source[{s, inv}] || (it->second == by_source[{s, inv}] && inv)))
                        out[i] = true, ++sum.pairs;
                }
            const auto delta = [&](bool path, bool related, const std::vector<double> *factor = nullptr)
            {
                std::vector<SwitchingAggressor> together;
                for (std::size_t i = 0; i < all.size(); ++i)
                {
                    const auto &w = path ? own[i] : all[i].windows;
                    if (w.empty() || (related && out[i]))
                        continue;
                    together.push_back({.pulse = &detail->pulses[i], .ramp = all[i].ramp, .share = all[i].from.farads / detail->victim_farads,
                                        .swing = all[i].swing * (factor ? (*factor)[i] : 1.0), .windows = w});
                }
                return together.empty() ? 0.0 : crosstalk_delta(victim, together, true).delay;
            };
            if (!here.any_time)
            {
                const double at_own = delta(true, false);
                double latest = at_own;
                const std::vector<std::vector<SwitchingWindow>> kept = own;
                const Switching all_of_it = windows_.switching(net, rf);
                for (const double ps : {2, 5, 10, 20, 40, 80, 160})
                {
                    Switching sooner = here;
                    sooner.ranges[0].first = sooner.ranges[0].last = here.ranges[0].first - ps * 1e-12;
                    if (std::ranges::none_of(all_of_it.ranges, [&](const SwitchingRange &x) { return x.clock == launch.clock && x.edge == launch.edge && x.first <= sooner.ranges[0].first; }))
                        break;
                    for (std::size_t i = 0; i < all.size(); ++i)
                        if (all[i].from.net != netlist::none)
                            own[i] = windows_.between(sooner, windows_.switching(all[i].from.net, 1 - rf));
                    ++sum.tried;
                    latest = std::max(latest, delta(true, false) - ps * 1e-12);
                }
                own = kept;
                sum.later += latest - at_own;
                sum.most_later = std::max(sum.most_later, latest - at_own);
                sum.over_ps += latest - at_own > 1e-12;
            }
            ++sum.edges;
            sum.aggressors += all.size();
            sum.delay[base] += delta(false, false);
            sum.delay[path_window] += delta(true, false);
            sum.delay[related] += delta(false, true);
            sum.delay[path_related] += delta(true, true);
            if (!small)
                return;
            // The small ones (below the share, or past the most): as much as three standard
            // deviations of how many of them switch against the net, each with the chance p.
            double s1 = 0, s2 = 0;
            std::vector<bool> tiny(all.size(), false);
            int kept = 0;
            for (std::size_t i = 0; i < all.size(); ++i)
            {
                if (all[i].from.net == netlist::none)
                    continue;
                const double share = all[i].from.farads / detail->victim_farads;
                tiny[i] = share < min_share || ++kept > most;
                if (tiny[i])
                    s1 += share, s2 += share * share;
            }
            for (int path : {0, 1})
                for (auto [p, into] : {std::pair{0.5, sum.half}, std::pair{0.1, sum.tenth}})
                {
                    const double part = s1 > 0 ? std::min(1.0, (p * s1 + 3 * std::sqrt(p * (1 - p) * s2)) / s1) : 1.0;
                    std::vector<double> factor(all.size(), 1.0);
                    for (std::size_t i = 0; i < all.size(); ++i)
                        if (tiny[i])
                            factor[i] = part;
                    into[path] += delta(path, false, &factor);
                }
        }

        const search::ClockNetwork &network() const { return windows_.arrivals().clocks().network(); }
        netlist::Index first_driver(netlist::Index net) const
        {
            for (const netlist::Index pin : n_.nets()[net].pins)
                if (n_.pins()[pin].drives())
                    return pin;
            return n_.nets()[net].pins.front();
        }
        static SaturatingDriver delaycalc_driver(double ramp, const delaycalc::Thresholds &th, int rf)
        {
            return SaturatingDriver::of(ramp, delaycalc::slew_start(th, rf), delaycalc::slew_end(th, rf));
        }
    };

    inline void res10(Engine &engine, const le::ReadView &view, le::StaScenarioId scenario, const std::vector<search::TimingPath> &paths)
    {
        const auto arrivals = engine.arrivals(view, scenario);
        const auto rc = engine.parasitics(view);
        if (!arrivals || !rc)
            return;
        const Exclusions exclusions(view.root(), scenario, (*arrivals)->graph().netlist());
        const Res10 some(view.root(), *arrivals, **rc, exclusions, {.limits = {.min_ratio = 0.03, .most = 10}, .windows = {}});
        const Res10 every(view.root(), *arrivals, **rc, exclusions, {.limits = {.min_ratio = 0, .most = 1000}, .windows = {}});
        Res10::Sum a, b;
        const std::size_t n = std::min<std::size_t>(paths.size(), 300);
        for (std::size_t k = 0; k < n; ++k)
        {
            const search::TimingPath &p = paths[k * paths.size() / n];
            const search::Tag launch = search::Arrivals::tag(p.check.launch);
            for (std::size_t i = 1; i < p.points.size(); ++i)
                if (const graph::EdgeId e = p.points[i].edge; e != graph::none && (*arrivals)->graph().edges()[e].kind == graph::EdgeKind::net)
                {
                    some.edge(a, e, p.points[i].rf, launch, p.points[i - 1].arrival, false, 0.03, 10);
                    every.edge(b, e, p.points[i].rf, launch, p.points[i - 1].arrival, true, 0.03, 10);
                }
        }
        const double ps = 1e12 / static_cast<double>(std::max<std::size_t>(n, 1));
        const auto show = [&](const char *name, const Res10::Sum &s)
        {
            std::printf("PATHS %-5s %zu paths, %zu nets, %zu neighbours (%zu clocks', %zu of the same source, %zu of opposite pairs): as it is %.1f, the path's own time %.1f, "
                        "related %.1f, both %.1f; small by chance, half %.1f (own time %.1f), tenth %.1f (own time %.1f) ps per path\n",
                        name, n, s.edges, s.aggressors, s.clocks, s.same_source, s.pairs, ps * s.delay[0], ps * s.delay[1], ps * s.delay[2], ps * s.delay[4], ps * s.half[0], ps * s.half[1],
                        ps * s.tenth[0], ps * s.tenth[1]);
        };
        std::printf("PATHS an earlier start ends later than the path's own by %.2f ps per path, at most %.2f ps, over 1 ps at %.0f of %zu nets, %zu starts tried\n", ps * a.later, 1e12 * a.most_later, a.over_ps, a.edges, a.tried);
        show("some", a);
        show("every", b);
        std::fflush(stdout);
    }
}
