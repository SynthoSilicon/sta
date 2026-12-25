#include "si/crosstalk.hpp"

#include "util/reuse.hpp"
#include "util/same_bits.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>

namespace sta::si
{
    using namespace delaycalc;
    using graph::EdgeId;
    using graph::VertexId;
    using netlist::Index;

    // One driver's transition, solved for some of its loads.
    struct CrosstalkCalculator::Case
    {
        double ohms = 0, farads = 0;
        std::vector<CaseAggressor> aggressors;
        std::vector<std::vector<Pulse>> pulses; // [aggressor][load]
        std::vector<Delta> deltas;              // per load
    };

    CrosstalkCalculator::CrosstalkCalculator(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals,
                                             const parasitics::ParasiticCache &parasitics, const Exclusions &exclusions, const CrosstalkOptions &options)
        : parasitics_(parasitics), exclusions_(exclusions), options_(options), windows_(root, std::move(arrivals), options.windows),
          delays_(*windows_.arrivals().clocks().delays_ptr()), graph_(delays_.graph()), n_(graph_.netlist())
    {
    }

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
                               const liberty::CompiledArc *arc = delays_.arc(e, mm);
                               for (int in_rf : {rise, fall})
                                   if (arc && delays_.edge(e).has(mm, in_rf, rf))
                                       ohms = std::max(ohms, driver_resistance(*arc, th, in_rf, rf, delays_.slew(graph_.edges()[e].from, mm, in_rf), load));
                           });
        if (ohms > 0 || !(load > 0))
            return ohms;
        const double low = slew_start(th, rf), high = slew_end(th, rf);
        return delays_.slew(driver, mm, rf) * (high - low) / (load * std::log((1 - low) / (1 - high)));
    }

    // Its first driver's supply, or 0 when not known.
    double CrosstalkCalculator::swing(Index net, int mm) const
    {
        for (const Index pin : n_.nets()[net].pins)
        {
            const netlist::FlatPin &p = n_.pins()[pin];
            const liberty::CompiledPin *lib = p.drives() ? delays_.lib_pin(pin, mm) : nullptr;
            if (!lib)
                continue;
            const graph::CornerBinding &binding = delays_.binding(mm);
            const liberty::CompiledCell &cell = *binding.cells[p.instance];
            const double volts = cell.rail_voltage(*lib, true).value_or(binding.libraries[p.instance]->data().nom_voltage) - cell.rail_voltage(*lib, false).value_or(0.0);
            if (volts > 0)
                return volts;
        }
        return 0;
    }

    // The fastest transition of a net's drivers, or 0 when none is known: an
    // input port without one, an ideal net.
    double CrosstalkCalculator::sharpest(Index net, int rf) const
    {
        double out = 0;
        for (const Index pin : n_.nets()[net].pins)
            if (n_.pins()[pin].drives())
                if (const double slew = delays_.slew(graph_.vertex(pin, true), early, rf); slew > 0 && (out == 0 || slew < out))
                    out = slew;
        return out;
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
        std::vector<CaseAggressor> out;
        for (Aggressor &a : select_aggressors(rc, parasitics_, farads, options_.limits, left_out))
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
            out.push_back(std::move(one));
        }
        return out;
    }

    std::vector<CrosstalkCalculator::Load> CrosstalkCalculator::loads(VertexId driver, const parasitics::NetRc &rc) const
    {
        std::vector<Load> out;
        graph_.for_each_out(driver,
                            [&](EdgeId e)
                            {
                                if (graph_.edges()[e].kind != graph::EdgeKind::net)
                                    return;
                                // A reduced network is two nodes: the driver's, and everything else's.
                                const auto node = rc.reduced_only() ? std::optional(1u) : rc.node_of(graph_.vertices()[graph_.edges()[e].to].pin);
                                if (node)
                                    out.push_back({e, *node});
                            });
        return out;
    }

    Result<CrosstalkCalculator::Case> CrosstalkCalculator::solve(VertexId driver, int mm, int rf, std::span<const Load> loads) const
    {
        Case out;
        const Index pin = graph_.vertices()[driver].pin, net = n_.pins()[pin].net;
        const auto corner = delays_.rc_corner(mm);
        const auto rc = corner ? parasitics_.find(net, *corner) : nullptr;
        if (!rc || rc->couplings.empty() || delays_.ideal(net) || delays_.wire_given(net, mm, rf) || ideal_clock(driver))
            return out;
        const bool reduced = rc->reduced_only();
        std::vector<double> caps = rc->ground_caps(1.0);
        if (reduced)
        {
            double couplings = 0;
            for (double c : caps)
                couplings += c;
            caps = {rc->reduced->c_near, rc->reduced->c_far + couplings};
        }
        const auto node_of = [&](Index p) { return reduced ? std::optional(p == pin ? 0u : 1u) : rc->node_of(p); };
        for (const Index p : n_.nets()[net].pins)
            if (const auto node = node_of(p))
                caps[*node] += (p == pin ? 0.0 : delays_.pin_capacitance(p, mm, rf)) + delays_.port_wire_capacitance(p, mm, rf);
        for (double c : caps)
            out.farads += c;
        const double ramp = delays_.slew(driver, mm, rf);
        out.aggressors = aggressors(*rc, net, mm, rf, out.farads, ramp);
        if (out.aggressors.empty())
            return out;

        out.ohms = driver_ohms(driver, mm, rf);
        const std::uint32_t near[] = {0}, far[] = {1};
        const double between[] = {reduced ? rc->reduced->r : 0.0}; // scaled already
        const parasitics::Resistors wire = reduced ? parasitics::Resistors{.a = near, .b = far, .ohms = between}
                                                   : parasitics::Resistors{.a = rc->res_a, .b = rc->res_b, .ohms = rc->res_ohms, .scale = rc->scales.r};
        const auto describe = [&](const Error &error) { return fail(error.id, std::format("crosstalk on net {}: {}", n_.nets()[net].name, error.text)); };
        const auto at = node_of(pin);
        if (!at)
            return fail("STA-DLY-006", std::format("the RC of net {} has no node for {}", n_.nets()[net].name, n_.pin_name(pin)));
        const auto solver = VictimSolver::of(
            {.node_count = static_cast<std::uint32_t>(caps.size()), .resistors = wire, .caps = caps, .driver = *at, .driver_ohms = out.ohms});
        if (!solver)
            return describe(solver.error());
        std::vector<std::uint32_t> receivers;
        for (const Load &load : loads)
            receivers.push_back(load.node);
        for (CaseAggressor &a : out.aggressors)
        {
            if (reduced)
                for (Injection &c : a.from.couplings)
                    c.node = 1;
            auto pulses = solver->noise(a.from.couplings, a.ramp, receivers);
            if (!pulses)
                return describe(pulses.error());
            out.pulses.push_back(std::move(*pulses));
        }
        std::vector<SwitchingAggressor> together(out.aggressors.size());
        for (std::size_t k = 0; k < loads.size(); ++k)
        {
            for (std::size_t i = 0; i < together.size(); ++i)
                together[i] = {.pulse = &out.pulses[i][k], .swing = out.aggressors[i].swing, .windows = out.aggressors[i].windows};
            const Index to = n_.pins()[graph_.vertices()[graph_.edges()[loads[k].edge].to].pin].instance;
            const VictimTransition victim{.wire = delays_.wire_model(loads[k].edge, mm, rf), .ramp = ramp, .at = load_fractions(delays_.thresholds(mm, to), rf)};
            out.deltas.push_back(crosstalk_delta(victim, together, mm == late));
        }
        return out;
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
                const auto corner = delays_.rc_corner(mm);
                const auto rc = corner ? parasitics_.find(net, *corner) : nullptr;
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
                    for (std::size_t k = 0; k < solved->deltas.size(); ++k)
                    {
                        const auto at = std::ranges::find(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), all[k].edge, &CrosstalkDelta::edge);
                        at->delay[mm][rf] = solved->deltas[k].delay;
                        at->slew[mm][rf] = solved->deltas[k].slew;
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

    Result<CaseDetail> CrosstalkCalculator::detail(EdgeId edge, int mm, int rf) const
    {
        const VertexId driver = graph_.edges()[edge].from;
        const Index net = n_.pins()[graph_.vertices()[driver].pin].net;
        const auto corner = delays_.rc_corner(mm);
        const auto rc = corner && net != netlist::none ? parasitics_.find(net, *corner) : nullptr;
        CaseDetail out;
        if (!rc)
            return out;
        std::vector<Load> one = loads(driver, *rc);
        std::erase_if(one, [&](const Load &load) { return load.edge != edge; });
        auto solved = solve(driver, mm, rf, one);
        if (!solved)
            return std::unexpected(solved.error());
        out.driver_ohms = solved->ohms;
        out.victim_farads = solved->farads;
        if (solved->deltas.empty())
            return out;
        out.aggressors = std::move(solved->aggressors);
        for (std::vector<Pulse> &pulses : solved->pulses)
            out.pulses.push_back(std::move(pulses.front()));
        out.delta = std::move(solved->deltas.front());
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
