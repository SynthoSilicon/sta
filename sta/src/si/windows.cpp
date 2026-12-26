#include "si/windows.hpp"

#include "delaycalc/ceff.hpp"
#include "search/clock_groups.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace sta::si
{
    using namespace delaycalc;
    using Relation = Windows::Pairs::Relation;
    using graph::VertexId;

    Windows::Windows(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals, const WindowOptions &options)
        : arrivals_(std::move(arrivals)), options_(options)
    {
        const search::ClockNetwork &network = arrivals_->clocks().network();
        const auto &clocks = network.clocks();
        clocks_ = clocks.size();
        pairs_.relations.assign(clocks_ * clocks_, Relation::timed);
        pairs_.steps.assign(clocks_ * clocks_, 0.0);
        for (std::size_t a = 0; a < clocks_; ++a)
            for (std::size_t b = 0; b < clocks_; ++b)
            {
                const std::size_t pair = a * clocks_ + b;
                pairs_.steps[pair] = search::common_step(clocks[a].period, clocks[b].period, options_.edge_limit);
                if (!(pairs_.steps[pair] > 0) || !clocks[a].valid || !clocks[b].valid)
                    pairs_.relations[pair] = Relation::any_time;
            }
        search::for_each_clock_group_pair(root, network,
                                          [&](const le::StaClockGroupsData &groups, int a, int b)
                                          {
                                              Relation &r = pairs_.relations[index(a, b)];
                                              if (groups.kind == le::StaClockGroupsKind::PHYSICALLY_EXCLUSIVE)
                                                  r = Relation::apart;
                                              else if (groups.kind == le::StaClockGroupsKind::ASYNCHRONOUS && r != Relation::apart)
                                                  r = Relation::any_time;
                                          });
    }

    Switching Windows::driver_switching(VertexId driver, int rf) const
    {
        const search::ClockArrivals &clock_arrivals = arrivals_->clocks();
        const search::ClockNetwork &network = clock_arrivals.network();
        const DelayCalc &delays = *clock_arrivals.delays_ptr();
        Switching out;
        if (!network.arcs_ptr()->makes(driver, rf))
            return out;

        // A ramp starts before its driver's delay threshold, where arrivals
        // are taken: by the most at the slowest slew.
        const netlist::Index instance = network.graph().netlist().pins()[network.graph().vertices()[driver].pin].instance;
        double before[2];
        for (int mm : {early, late})
            before[mm] = progress(delays.thresholds(mm, instance).output[rf], rf) * delays.slew(driver, mm, rf);
        std::map<std::pair<int, int>, std::pair<double, double>> ranges;
        const double sigmas = clock_arrivals.sigmas();
        const auto add = [&](int clock, int edge, double first, double last, double first_variance, double last_variance)
        {
            if (first != first && last != last)
                return;
            // Only one analysis has it when set_sense or a constant leaves the other out.
            if (first != first)
            {
                first = last;
                first_variance = last_variance;
            }
            if (last != last)
            {
                last = first;
                last_variance = first_variance;
            }
            // As early and as late as it may come (statistical timing).
            if (sigmas != 0)
            {
                first -= sigmas * std::sqrt(first_variance);
                last += sigmas * std::sqrt(last_variance);
            }
            first -= std::max(before[early], before[late]);
            last -= std::min(before[early], before[late]);
            const auto [it, added] = ranges.try_emplace({clock, edge}, first, std::max(first, last));
            if (!added)
            {
                it->second.first = std::min(it->second.first, first);
                it->second.second = std::max(it->second.second, last);
            }
        };

        for (const search::Arrival &a : arrivals_->at(driver))
        {
            const search::Tag tag = search::Arrivals::tag(a.tag);
            if (a.v[early][rf] != a.v[early][rf] && a.v[late][rf] != a.v[late][rf])
                continue;
            if (tag.clock < 0)
                out.any_time = true;
            else if (!tag.no_latency) // the same paths have one with it
                add(tag.clock, tag.edge, a.v[early][rf], a.v[late][rf], arrivals_->variance(a, early, rf), arrivals_->variance(a, late, rf));
        }
        for (const search::ClockNetwork::At &at : network.at(driver))
        {
            const search::ClockPoint &point = network.points(at.clock)[static_cast<std::size_t>(at.point)];
            for (int edge : {0, 1})
            {
                if (!point.reaches(edge, rf))
                    continue;
                if (!point.propagated || !network.clocks()[static_cast<std::size_t>(at.clock)].valid)
                    out.any_time = true;
                else
                    add(at.clock, edge, clock_arrivals.raw(at.clock, at.point, early, edge, rf), clock_arrivals.raw(at.clock, at.point, late, edge, rf),
                        clock_arrivals.variance(at.clock, at.point, early, edge, rf), clock_arrivals.variance(at.clock, at.point, late, edge, rf));
            }
        }
        // It may switch, but nothing says when.
        if (ranges.empty())
            out.any_time = true;
        if (!out.any_time)
            for (const auto &[from, range] : ranges)
                out.ranges.push_back({from.first, from.second, range.first, range.second});
        return out;
    }

    Switching Windows::switching(netlist::Index net, int rf) const
    {
        const graph::TimingGraph &graph = arrivals_->graph();
        const netlist::FlatNetlist &n = graph.netlist();
        Switching out;
        for (const netlist::Index pin : n.nets()[net].pins)
        {
            if (!n.pins()[pin].drives())
                continue;
            Switching one = driver_switching(graph.vertex(pin, true), rf);
            out.any_time = out.any_time || one.any_time;
            out.ranges.insert(out.ranges.end(), one.ranges.begin(), one.ranges.end());
        }
        if (out.any_time)
            out.ranges.clear();
        return out;
    }

    std::vector<SwitchingWindow> Windows::between(const Switching &victim, const Switching &aggressor) const
    {
        const std::vector<SwitchingWindow> any_time{SwitchingWindow{}};
        if (victim.never() || aggressor.never())
            return {};
        if (victim.any_time || aggressor.any_time)
            return any_time;
        const auto &clocks = arrivals_->clocks().network().clocks();
        std::vector<SwitchingWindow> out;
        for (const SwitchingRange &v : victim.ranges)
            for (const SwitchingRange &a : aggressor.ranges)
            {
                const Relation how = pairs_.relations[index(v.clock, a.clock)];
                if (how == Relation::apart)
                    continue;
                if (how == Relation::any_time || options_.infinite)
                    return any_time;
                const double step = pairs_.steps[index(v.clock, a.clock)];
                const double first = a.first - v.last, last = a.last - v.first;
                if (last - first >= step)
                    return any_time;
                // Edges of one clock and of the other are at every distance that
                // differs by a multiple of `step`.
                const std::vector<double> &vw = clocks[static_cast<std::size_t>(v.clock)].waveform, &aw = clocks[static_cast<std::size_t>(a.clock)].waveform;
                for (std::size_t i = static_cast<std::size_t>(v.edge); i < vw.size(); i += 2)
                    for (std::size_t j = static_cast<std::size_t>(a.edge); j < aw.size(); j += 2)
                    {
                        // The first one at or after 0.
                        const double at = first + aw[j] - vw[i];
                        const double from = at - std::floor(at / step) * step;
                        out.push_back({from, from + (last - first), step});
                    }
            }
        std::ranges::sort(out, {}, [](const SwitchingWindow &w) { return std::pair(w.period, w.first); });
        std::vector<SwitchingWindow> merged;
        for (const SwitchingWindow &w : out)
            if (!merged.empty() && merged.back().period == w.period && w.first <= merged.back().last)
                merged.back().last = std::max(merged.back().last, w.last);
            else
                merged.push_back(w);
        return merged;
    }
}
