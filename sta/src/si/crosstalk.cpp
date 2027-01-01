#include "si/crosstalk.hpp"

#include "util/reuse.hpp"
#include "util/same_bits.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numeric>
#include <optional>

namespace sta::si
{
    using namespace delaycalc;
    using graph::EdgeId;
    using graph::VertexId;
    using netlist::Index;

    // The neighbours of one driver's transition and their noise at some of its loads.
    struct CrosstalkCalculator::Case
    {
        double ohms = 0, farads = 0;
        std::vector<CaseAggressor> aggressors;
        std::vector<std::vector<Pulse>> pulses; // [aggressor][load]
    };

    // Whether it only carries clocks whose network is ideal: its delay is never used.
    bool CrosstalkCalculator::ideal_clock(VertexId driver) const
    {
        const search::ClockNetwork &network = windows_.arrivals().clocks().network();
        const auto at = network.at(driver);
        return !at.empty() && windows_.arrivals().at(driver).empty() &&
               std::ranges::none_of(at, [&](const auto &a) { return network.points(a.clock)[static_cast<std::size_t>(a.point)].propagated; });
    }

    // The resistance a switching driver has: the weakest of the arcs that make
    // the transition. Without tables that say (a port), the one that makes its
    // transition into its load.
    double CrosstalkCalculator::driver_ohms(VertexId driver, int mm, int rf) const
    {
        const Index instance = n_.pins()[graph_.vertices()[driver].pin].instance;
        const Thresholds &th = delays_.thresholds(mm, instance);
        const double load = delays_.load(driver, mm, rf);
        double ohms = 0;
        graph_.for_each_in(driver,
                           [&](EdgeId e)
                           {
                               const le::liberty::CompiledArc *arc = delays_.arc(e, mm);
                               for (int in_rf : {rise, fall})
                                   if (arc && delays_.edge(e).has(mm, in_rf, rf))
                                       ohms = std::max(ohms, driver_resistance(*arc, th, in_rf, rf, delays_.slew(graph_.edges()[e].from, mm, in_rf), load));
                           });
        if (ohms > 0 || !(load > 0))
            return ohms;
        const double low = slew_start(th, rf), high = slew_end(th, rf);
        return delays_.slew(driver, mm, rf) * (high - low) / (load * std::log((1 - low) / (1 - high)));
    }

    std::vector<CaseAggressor> CrosstalkCalculator::aggressors(const parasitics::NetRc &rc, Index net, int mm, int rf, double farads, double ramp) const
    {
        // Against the victim for the latest it can be, with it for the earliest.
        const int other_rf = mm == late ? 1 - rf : rf;
        const Switching victim = windows_.switching(net, rf);
        if (victim.never())
            return {};
        std::vector<std::pair<Index, std::vector<SwitchingWindow>>> windows;
        const auto left_out = [&](Index other)
        {
            if (exclusions_.excluded(net, other))
                return true;
            auto w = windows_.between(victim, windows_.switching(other, other_rf));
            if (w.empty())
                return true;
            windows.emplace_back(other, std::move(w));
            return false;
        };
        const double volts = swing(net, mm);
        const auto case_of = [&](Aggressor &a)
        {
            CaseAggressor one;
            if (a.net == netlist::none)
                one.windows = {SwitchingWindow{}};
            else
            {
                one.windows = std::move(std::ranges::find(windows, a.net, &std::pair<Index, std::vector<SwitchingWindow>>::first)->second);
                one.ramp = sharpest(a.net, other_rf);
                if (const double theirs = swing(a.net, mm); theirs > 0 && volts > 0)
                    one.swing = theirs / volts;
            }
            // Not known: as fast as the victim.
            if (!(one.ramp > 0))
                one.ramp = ramp;
            one.from = std::move(a);
            return one;
        };
        Aggressors all = select_aggressors(rc, parasitics_, farads, options_.limits, left_out);
        std::vector<CaseAggressor> out;
        for (Aggressor &a : all.large)
            out.push_back(case_of(a));
        if (all.small.empty())
            return out;
        // The small ones as one, whose ramp makes as much current as all of theirs.
        std::vector<CaseAggressor> small;
        CaseAggressor together;
        together.swing = 0;
        for (Aggressor &a : all.small)
        {
            small.push_back(case_of(a));
            together.swing = std::max(together.swing, small.back().swing);
        }
        double charge = 0, current = 0;
        for (CaseAggressor &one : small)
        {
            const double swing = one.swing / together.swing, theirs = one.from.farads * swing;
            together.from.farads += one.from.farads;
            charge += theirs;
            current += one.ramp > 0 ? theirs / one.ramp : 0;
            for (const Injection &c : one.from.couplings)
                together.from.couplings.push_back({c.node, c.farads * swing});
            together.small.push_back({theirs, std::move(one.windows)});
            together.small_nets.push_back(one.from.net);
        }
        for (SmallNeighbour &one : together.small)
            one.part /= charge;
        together.ramp = current > 0 ? charge / current : 0;
        out.push_back(std::move(together));
        return out;
    }

    Result<CrosstalkCalculator::Case> CrosstalkCalculator::solve(VertexId driver, int mm, int rf, std::span<const Load> loads) const
    {
        Case out;
        const Index pin = graph_.vertices()[driver].pin, net = n_.pins()[pin].net;
        const auto rc = network(net, mm);
        if (!rc || rc->couplings.empty() || delays_.ideal(net) || delays_.wire_given(net, mm, rf) || ideal_clock(driver))
            return out;
        const std::vector<double> caps = capacitances(pin, *rc, mm, rf);
        for (double c : caps)
            out.farads += c;
        out.aggressors = aggressors(*rc, net, mm, rf, out.farads, delays_.slew(driver, mm, rf));
        if (out.aggressors.empty())
            return out;

        out.ohms = driver_ohms(driver, mm, rf);
        const auto victim_net = solver(pin, *rc, caps, out.ohms);
        if (!victim_net)
            return std::unexpected(victim_net.error());
        for (CaseAggressor &a : out.aggressors)
        {
            auto pulses = noise(*victim_net, *rc, a.from, a.ramp, loads);
            if (!pulses)
                return std::unexpected(pulses.error());
            out.pulses.push_back(std::move(*pulses));
        }
        return out;
    }

    Delta CrosstalkCalculator::delta(const Case &solved, std::size_t k, EdgeId edge, int mm, int rf, double ramp) const
    {
        std::vector<SwitchingAggressor> together(solved.aggressors.size());
        for (std::size_t i = 0; i < together.size(); ++i)
        {
            const CaseAggressor &a = solved.aggressors[i];
            double coupled = a.from.farads;
            if (!a.small.empty())
                coupled = std::accumulate(a.from.couplings.begin(), a.from.couplings.end(), 0.0, [](double sum, const Injection &c) { return sum + c.farads; });
            together[i] = {.pulse = &solved.pulses[i][k], .ramp = a.ramp, .share = coupled / solved.farads, .swing = a.swing, .windows = a.windows, .small = a.small, .chance = options_.limits.small_chance};
        }
        const auto instance = [&](VertexId v) { return n_.pins()[graph_.vertices()[v].pin].instance; };
        const Thresholds &from = delays_.thresholds(mm, instance(graph_.edges()[edge].from));
        const VictimTransition victim{.wire = delays_.wire_model(edge, mm, rf),
                                      .ramp = ramp,
                                      .tau = solved.ohms * solved.farads,
                                      .driver = SaturatingDriver::of(ramp, slew_start(from, rf), slew_end(from, rf)),
                                      .at = load_fractions(delays_.thresholds(mm, instance(graph_.edges()[edge].to)), rf, delays_.crossing(edge, mm))};
        return crosstalk_delta(victim, together, mm == late);
    }

    Switching CrosstalkCalculator::switching_of(EdgeId edge, int mm, int rf, const search::PathSwitching &own) const
    {
        const Index pin = graph_.vertices()[graph_.edges()[edge].from].pin;
        // The ramp starts before its delay threshold, where arrivals are taken.
        const double before = progress(delays_.thresholds(mm, n_.pins()[pin].instance).output[rf], rf) * own.slew;
        return {.ranges = {{own.clock, own.clock_edge, own.first - before, own.last - before}}};
    }

    Result<std::vector<CrosstalkDelta>> CrosstalkCalculator::net(Index net) const
    {
        std::vector<CrosstalkDelta> out;
        for (const Index pin : n_.nets()[net].pins)
        {
            if (!n_.pins()[pin].drives())
                continue;
            const VertexId driver = graph_.vertex(pin, true);
            const std::size_t first = out.size();
            graph_.for_each_out(driver,
                                [&](EdgeId e)
                                {
                                    if (graph_.edges()[e].kind == graph::EdgeKind::net)
                                        out.push_back({.edge = e});
                                });
            for (int mm : {early, late})
            {
                const auto rc = network(net, mm);
                if (!rc || rc->couplings.empty())
                    continue;
                const std::vector<Load> all = loads(driver, *rc);
                for (int rf : {rise, fall})
                {
                    if (std::ranges::none_of(all, [&](const Load &load) { return delays_.edge(load.edge).has(mm, rf, rf); }))
                        continue;
                    const auto solved = solve(driver, mm, rf, all);
                    if (!solved)
                        return std::unexpected(solved.error());
                    if (solved->aggressors.empty())
                        continue;
                    const double ramp = delays_.slew(driver, mm, rf);
                    for (std::size_t k = 0; k < all.size(); ++k)
                    {
                        const auto at = std::ranges::find(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), all[k].edge, &CrosstalkDelta::edge);
                        const Delta d = delta(*solved, k, all[k].edge, mm, rf, ramp);
                        at->delay[mm][rf] = d.delay;
                        at->slew[mm][rf] = d.slew;
                    }
                }
            }
        }
        std::erase_if(out,
                      [](const CrosstalkDelta &d)
                      {
                          const auto zero = [](double x) { return x == 0; };
                          return std::ranges::all_of(std::span(&d.delay[0][0], 4), zero) && std::ranges::all_of(std::span(&d.slew[0][0], 4), zero);
                      });
        std::ranges::sort(out, {}, &CrosstalkDelta::edge);
        return out;
    }

    Result<CrosstalkCalculator::Case> CrosstalkCalculator::solve(EdgeId edge, int mm, int rf) const
    {
        const VertexId driver = graph_.edges()[edge].from;
        const auto rc = network(n_.pins()[graph_.vertices()[driver].pin].net, mm);
        if (!rc)
            return Case();
        std::vector<Load> one = loads(driver, *rc);
        std::erase_if(one, [&](const Load &load) { return load.edge != edge; });
        return one.empty() ? Case() : solve(driver, mm, rf, one);
    }

    Result<CaseDetail> CrosstalkCalculator::detail(EdgeId edge, int mm, int rf, const search::PathSwitching *own) const
    {
        auto solved = solve(edge, mm, rf);
        if (!solved)
            return std::unexpected(solved.error());
        CaseDetail out;
        out.driver_ohms = solved->ohms;
        out.victim_farads = solved->farads;
        if (solved->aggressors.empty())
            return out;
        if (own)
        {
            const Switching victim = switching_of(edge, mm, rf, *own);
            for (CaseAggressor &a : solved->aggressors)
                set_windows(a, victim, switchings(a, mm, rf));
        }
        out.delta = delta(*solved, 0, edge, mm, rf, own ? own->slew : delays_.slew(graph_.edges()[edge].from, mm, rf));
        out.aggressors = std::move(solved->aggressors);
        for (std::vector<Pulse> &pulses : solved->pulses)
            out.pulses.push_back(std::move(pulses.front()));
        return out;
    }

    Switching CrosstalkCalculator::switching(Index aggressor, int mm, int rf) const
    {
        return aggressor == netlist::none ? Switching{.any_time = true} : windows_.switching(aggressor, mm == late ? 1 - rf : rf);
    }

    std::vector<Switching> CrosstalkCalculator::switchings(const CaseAggressor &a, int mm, int rf) const
    {
        if (a.small.empty())
            return {switching(a.from.net, mm, rf)};
        std::vector<Switching> out;
        for (const Index net : a.small_nets)
            out.push_back(switching(net, mm, rf));
        return out;
    }

    void CrosstalkCalculator::set_windows(CaseAggressor &a, const Switching &victim, std::span<const Switching> own) const
    {
        if (a.small.empty())
            a.windows = windows_.between(victim, own.front());
        for (std::size_t i = 0; i < a.small.size(); ++i)
            a.small[i].windows = windows_.between(victim, own[i]);
    }

    // A net edge solved, and its neighbours' own switching.
    struct PathCrosstalkCalculator::Solved
    {
        bool failed = false;
        CrosstalkCalculator::Case solved;
        std::vector<std::vector<Switching>> neighbours; // more than one for small ones together
    };

    std::size_t PathCrosstalkCalculator::Hash::operator()(const Key &k) const
    {
        const auto bits = [](double x) { return std::bit_cast<std::uint64_t>(x); };
        std::uint64_t h = k.edge;
        for (const std::uint64_t x : {static_cast<std::uint64_t>(4 * k.own.clock_edge + 2 * k.mm + k.rf), static_cast<std::uint64_t>(k.own.clock), bits(k.own.first), bits(k.own.last), bits(k.own.slew)})
            h = (h ^ x) * 0x9E3779B97F4A7C15ull, h ^= h >> 32;
        return h;
    }

    PathCrosstalkCalculator::PathCrosstalkCalculator(std::shared_ptr<const CrosstalkCalculator> calculator) : calculator_(std::move(calculator)) {}
    PathCrosstalkCalculator::~PathCrosstalkCalculator() = default;

    std::optional<search::PathNoise> PathCrosstalkCalculator::operator()(EdgeId edge, int mm, int rf, const search::PathSwitching &own)
    {
        const Key key{edge, mm, rf, own};
        if (const auto it = results_.find(key); it != results_.end())
            return it->second;
        std::unique_ptr<Solved> &at = solved_[Key{edge, mm, rf, {}}];
        if (!at)
        {
            at = std::make_unique<Solved>();
            if (auto solved = calculator_->solve(edge, mm, rf))
                at->solved = std::move(*solved);
            else
                at->failed = true;
            for (const CaseAggressor &a : at->solved.aggressors)
                at->neighbours.push_back(calculator_->switchings(a, mm, rf));
        }
        std::optional<search::PathNoise> out;
        if (!at->failed)
        {
            out.emplace();
            if (!at->solved.aggressors.empty())
            {
                const Switching victim = calculator_->switching_of(edge, mm, rf, own);
                for (std::size_t i = 0; i < at->neighbours.size(); ++i)
                    calculator_->set_windows(at->solved.aggressors[i], victim, at->neighbours[i]);
                const Delta d = calculator_->delta(at->solved, 0, edge, mm, rf, own.slew);
                *out = {d.delay, d.slew};
            }
        }
        // Enough for the paths looked at next, which share most of their nets.
        if (solved_.size() >= most_solved)
            solved_.clear();
        if (results_.size() >= most_results)
            results_.clear();
        results_.emplace(key, out);
        return out;
    }

    namespace
    {
        bool same(const CrosstalkDelta &a, const CrosstalkDelta &b)
        {
            return a.edge == b.edge && util::same_bits(a.delay, b.delay) && util::same_bits(a.slew, b.slew);
        }
    }

    void Crosstalk::gather()
    {
        std::vector<CrosstalkDelta> all;
        for (const auto &net : nets_)
            all.insert(all.end(), net.begin(), net.end());
        std::ranges::sort(all, {}, &CrosstalkDelta::edge);
        if (!deltas_ || !std::ranges::equal(*deltas_, all, same))
            deltas_ = std::make_shared<const std::vector<CrosstalkDelta>>(std::move(all));
    }

    Result<std::shared_ptr<const Crosstalk>> Crosstalk::run(const CrosstalkCalculator &calculator, std::size_t nets, util::Executor *executor)
    {
        auto empty = std::make_shared<Crosstalk>();
        std::vector<Index> all(nets);
        for (std::size_t i = 0; i < nets; ++i)
            all[i] = static_cast<Index>(i);
        return update(std::move(empty), calculator, graph::none, nets, all, executor);
    }

    Result<std::shared_ptr<const Crosstalk>> Crosstalk::update(std::shared_ptr<const Crosstalk> previous, const CrosstalkCalculator &calculator, std::uint32_t kept,
                                                               std::size_t nets, std::span<const Index> changed, util::Executor *executor)
    {
        std::shared_ptr<Crosstalk> out = util::reuse(std::move(previous));
        graph::refit(out->nets_, kept, nets);
        std::vector<std::optional<Error>> errors(changed.size());
        const auto body = [&](std::size_t begin, std::size_t end)
        {
            for (std::size_t i = begin; i < end; ++i)
                if (auto deltas = calculator.net(changed[i]))
                    out->nets_[changed[i]] = std::move(*deltas);
                else
                    errors[i] = deltas.error();
        };
        if (executor)
            executor->parallel_for(changed.size(), 16, body);
        else
            body(0, changed.size());
        for (const auto &error : errors)
            if (error)
                return std::unexpected(*error);
        out->gather();
        return out;
    }

    double largest_change(std::span<const CrosstalkDelta> a, std::span<const CrosstalkDelta> b)
    {
        static const CrosstalkDelta none;
        double out = 0;
        const auto compare = [&](const CrosstalkDelta &x, const CrosstalkDelta &y)
        {
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    out = std::max(out, std::abs(x.delay[mm][rf] - y.delay[mm][rf]));
        };
        for (std::size_t i = 0, j = 0; i < a.size() || j < b.size();)
            if (j == b.size() || (i < a.size() && a[i].edge < b[j].edge))
                compare(a[i++], none);
            else if (i == a.size() || b[j].edge < a[i].edge)
                compare(none, b[j++]);
            else
                compare(a[i++], b[j++]);
        return out;
    }
}
