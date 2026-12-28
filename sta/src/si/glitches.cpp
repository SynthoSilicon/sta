#include "si/glitches.hpp"

#include "search/mode_arcs.hpp"
#include "si/saturating_driver.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace sta::si
{
    using namespace delaycalc;
    using graph::EdgeId;
    using graph::VertexId;
    using netlist::Index;

    namespace
    {
        bool held_high(NoiseRegion region) { return region == NoiseRegion::below_high || region == NoiseRegion::above_high; }
        // The transition of the neighbours that push it there.
        int pushed_by(NoiseRegion region) { return region == NoiseRegion::above_low || region == NoiseRegion::above_high ? rise : fall; }

        le::LibertyTableKind immunity(NoiseRegion region)
        {
            using K = le::LibertyTableKind;
            switch (region)
            {
            case NoiseRegion::below_high: return K::NOISE_IMMUNITY_HIGH;
            case NoiseRegion::above_low: return K::NOISE_IMMUNITY_LOW;
            case NoiseRegion::above_high: return K::NOISE_IMMUNITY_ABOVE_HIGH;
            case NoiseRegion::below_low: break;
            }
            return K::NOISE_IMMUNITY_BELOW_LOW;
        }
    }

    le::StaGlitchType glitch_type(NoiseRegion region)
    {
        switch (region)
        {
        case NoiseRegion::above_low:
            return le::StaGlitchType::LOW_UP;
        case NoiseRegion::below_high:
            return le::StaGlitchType::HIGH_DOWN;
        case NoiseRegion::above_high:
            return le::StaGlitchType::HIGH_UP;
        case NoiseRegion::below_low:
            break;
        }
        return le::StaGlitchType::LOW_DOWN;
    }

    CoupledNets coupled_nets(const parasitics::ParasiticCache &parasitics, std::size_t nets, std::span<const std::optional<le::RcCornerId>> corners)
    {
        CoupledNets out{.nets = nets};
        for (std::size_t i = 0; i < nets; ++i)
        {
            const auto net = static_cast<Index>(i);
            bool known = false, estimated = false;
            for (const auto &corner : corners)
            {
                const auto rc = corner ? parasitics.find(net, *corner) : nullptr;
                if (!rc || !(rc->scales.cc > 0))
                    continue;
                for (const parasitics::Coupling &c : rc->couplings)
                {
                    if (!(c.farads > 0))
                        continue;
                    if (!c.other.valid())
                        estimated = true;
                    else if (const Index other = parasitics.net_of(c.other); other != netlist::none && other != net)
                        known = true;
                }
            }
            out.coupled += known;
            out.estimated += estimated && !known;
        }
        return out;
    }

    // One driver holding its net against its neighbours, at some of its loads.
    struct GlitchCalculator::Case
    {
        bool disturbed = false;
        std::optional<HoldingResistance> holding;
        Neighbours neighbours;
        std::vector<std::vector<Pulse>> pulses; // [aggressor][load]
        std::vector<CombinedGlitch> glitches;   // per load
    };

    GlitchCalculator::GlitchCalculator(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals, const parasitics::ParasiticCache &parasitics,
                                       const Exclusions &exclusions, const GlitchOptions &options)
        : NetReader(root, std::move(arrivals), parasitics, exclusions, options.neighbours), glitch_options_(options), alike_(alike())
    {
    }

    bool GlitchCalculator::alike() const
    {
        const graph::CornerBinding &first = delays_.binding(early), &second = delays_.binding(late);
        if (delays_.rc_corner(early) != delays_.rc_corner(late) || first.cells != second.cells || first.libraries != second.libraries)
            return false;
        // set_load -min and -max.
        for (Index net = 0; net < n_.nets().size(); ++net)
            for (const int rf : {rise, fall})
            {
                if (delays_.wire_given(net, early, rf) != delays_.wire_given(net, late, rf))
                    return false;
                for (const Index pin : n_.nets()[net].pins)
                    if (delays_.pin_capacitance(pin, early, rf) != delays_.pin_capacitance(pin, late, rf) ||
                        delays_.port_wire_capacitance(pin, early, rf) != delays_.port_wire_capacitance(pin, late, rf) ||
                        (n_.pins()[pin].drives() && delays_.load(graph_.vertex(pin, true), early, rf) != delays_.load(graph_.vertex(pin, true), late, rf)))
                        return false;
            }
        return true;
    }

    std::span<const int> GlitchCalculator::analyses() const
    {
        static constexpr int both[] = {early, late};
        return std::span(both).first(alike_ ? 1 : 2);
    }

    double GlitchCalculator::rail(Index net, int mm) const
    {
        double volts = swing(net, mm);
        for (const Index pin : n_.nets()[net].pins)
            if (!(volts > 0))
                volts = supply(pin, mm);
        return volts;
    }

    GlitchCalculator::Neighbours GlitchCalculator::neighbours(const parasitics::NetRc &rc, int mm, int rf, double farads) const
    {
        Neighbours out;
        std::vector<std::pair<Index, Switching>> switching;
        const auto left_out = [&](Index other)
        {
            if (exclusions_.excluded(rc.net, other))
                return true;
            Switching s = windows_.switching(other, rf);
            if (s.never())
                return true;
            switching.emplace_back(other, std::move(s));
            return false;
        };
        out.aggressors = select_aggressors(rc, parasitics_, farads, options_.limits, left_out);
        std::erase_if(out.aggressors, [](const Aggressor &a) { return a.net == netlist::none; });
        const std::size_t n = out.aggressors.size();
        const double volts = rail(rc.net, mm);
        std::vector<Switching> when(n);
        for (std::size_t i = 0; i < n; ++i)
        {
            const Index net = out.aggressors[i].net;
            const double theirs = swing(net, mm);
            out.swings.push_back(theirs > 0 ? theirs : volts);
            out.ramps.push_back(sharpest(net, rf));
            when[i] = std::move(std::ranges::find(switching, net, &std::pair<Index, Switching>::first)->second);
        }
        out.apart.assign(n * n, 0);
        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t j = 0; j < n; ++j)
                out.apart[i * n + j] = i != j && windows_.between(when[i], when[j]).empty();
        // The sum of intervals is highest where one of them starts or ends. Those
        // that switch at any time are there whenever the others are.
        for (std::size_t i = 0; i < n; ++i)
            for (const SwitchingRange &range : when[i].ranges)
                for (const double at : {range.first, range.last})
                {
                    const Switching pivot{.ranges = {{range.clock, range.edge, at, at}}};
                    GlitchPlacement p{.pivot = i, .windows = std::vector<std::vector<SwitchingWindow>>(n)};
                    for (std::size_t j = 0; j < n; ++j)
                        if (j != i)
                            p.windows[j] = windows_.between(pivot, when[j]);
                    out.placements.push_back(std::move(p));
                    if (range.first == range.last)
                        break;
                }
        return out;
    }

    std::optional<HoldingResistance> GlitchCalculator::holding(VertexId driver, int mm, NoiseRegion region, double farads) const
    {
        const Index pin = graph_.vertices()[driver].pin, instance = n_.pins()[pin].instance;
        const int rf = held_high(region) ? rise : fall;
        if (instance == netlist::none)
        {
            // A port: whatever makes its transition into its load holds it.
            const double slew = delays_.slew(driver, late, rf);
            const Thresholds &th = delays_.thresholds(mm, instance);
            const double low = slew_start(th, rf), high = slew_end(th, rf);
            if (!(slew > 0) || !(farads > 0))
                return std::nullopt;
            const double ohms = slew * (high - low) / (farads * std::log((1 - low) / (1 - high)));
            return HoldingResistance{ohms * SaturatingDriver::held(low, high), HoldingSource::transition};
        }
        const liberty::CompiledPin *lib = delays_.lib_pin(pin, mm);
        if (!lib)
            return std::nullopt;
        const graph::CornerBinding &binding = delays_.binding(mm);
        const liberty::CompiledCell &cell = *binding.cells[instance];
        return holding_resistance(*binding.libraries[instance], cell, static_cast<int>(lib - cell.pins.data()), region, delays_.thresholds(mm, instance), farads);
    }

    Result<GlitchCalculator::Case> GlitchCalculator::solve(VertexId driver, int mm, NoiseRegion region, std::span<const Load> loads) const
    {
        Case out;
        const Index pin = graph_.vertices()[driver].pin, net = n_.pins()[pin].net;
        const auto rc = network(net, mm);
        const int rf = pushed_by(region);
        const int held = held_high(region) ? rise : fall;
        if (!rc || rc->couplings.empty() || loads.empty() || delays_.ideal(net) || delays_.wire_given(net, mm, held))
            return out;
        const auto &arcs = windows_.arrivals().clocks().network().arcs_ptr();
        if (const auto value = arcs ? arcs->value(driver) : std::nullopt; value && *value != held_high(region))
            return out;
        if (arcs && arcs->off(driver))
            return out; // nothing holds a value there
        const std::vector<double> caps = capacitances(pin, *rc, mm, held);
        double farads = 0;
        for (double c : caps)
            farads += c;
        out.neighbours = neighbours(*rc, mm, rf, farads);
        if (out.neighbours.aggressors.empty())
            return out;
        out.disturbed = true;
        out.holding = holding(driver, mm, region, farads);
        if (!out.holding)
            return out;
        // Not known: as fast as the net itself switches, or would through what holds it.
        double usual = sharpest(net, rf);
        if (!(usual > 0))
        {
            const Thresholds &th = delays_.thresholds(mm, n_.pins()[pin].instance);
            const double low = slew_start(th, rf), high = slew_end(th, rf);
            usual = out.holding->ohms * farads * std::log((1 - low) / (1 - high)) / (high - low);
            if (out.holding->source == HoldingSource::transition)
                usual /= SaturatingDriver::held(low, high);
        }
        for (double &ramp : out.neighbours.ramps)
            if (!(ramp > 0))
                ramp = usual;
        const auto disturb = [&]() -> Result<void>
        {
            const auto held_net = solver(pin, *rc, caps, out.holding->ohms);
            if (!held_net)
                return std::unexpected(held_net.error());
            out.pulses.clear();
            out.glitches.clear();
            for (std::size_t i = 0; i < out.neighbours.aggressors.size(); ++i)
            {
                auto pulses = noise(*held_net, *rc, out.neighbours.aggressors[i], out.neighbours.ramps[i], loads);
                if (!pulses)
                    return std::unexpected(pulses.error());
                out.pulses.push_back(std::move(*pulses));
            }
            std::vector<GlitchSource> sources(out.pulses.size());
            for (std::size_t k = 0; k < loads.size(); ++k)
            {
                for (std::size_t i = 0; i < sources.size(); ++i)
                    sources[i] = {&out.pulses[i][k], out.neighbours.swings[i]};
                out.glitches.push_back(worst_glitch(sources, out.neighbours.placements, out.neighbours.apart));
            }
            return {};
        };
        const double volts = rail(net, mm);
        if (out.holding->source != HoldingSource::transition || !(volts > 0) || region == NoiseRegion::above_high || region == NoiseRegion::below_low)
        {
            // Beyond the rail a transistor holds more than near it: not counted.
            if (auto done = disturb(); !done)
                return std::unexpected(done.error());
            return out;
        }
        // The farther the net is from the rail the less a transistor holds it. With the resistance for
        // a height, no glitch up to that is too low; so from half the supply down (or up),
        // until the glitch is about as high as what it was made for.
        double height = SaturatingDriver::knee;
        for (int i = 0; i < 4; ++i)
        {
            out.holding = out.holding->at(height);
            if (auto done = disturb(); !done)
                return std::unexpected(done.error());
            const double reached = std::ranges::max(out.glitches, {}, &CombinedGlitch::height).height / volts;
            if (std::abs(reached - height) < 0.02)
                break;
            height = reached;
        }
        return out;
    }

    void GlitchCalculator::limit(Glitch &glitch, int mm) const
    {
        const VertexId to = graph_.edges()[glitch.edge].to;
        const Index pin = graph_.vertices()[to].pin;
        glitch.limit = std::numeric_limits<double>::infinity();
        // The least over the arcs from the pin: which one counts depends on the
        // cell's other inputs.
        graph_.for_each_out(to,
                            [&](EdgeId e)
                            {
                                const liberty::CompiledArc *arc = graph_.edges()[e].kind == graph::EdgeKind::cell ? delays_.arc(e, mm) : nullptr;
                                const liberty::CompiledTable *table = arc ? arc->table(immunity(glitch.region)) : nullptr;
                                if (!table)
                                    return;
                                const int out_rf = held_high(glitch.region) ? rise : fall;
                                const double bears = table->lookup_clamped({.output_load = delays_.load(graph_.edges()[e].to, mm, out_rf), .input_noise_width = glitch.width});
                                glitch.limit = std::min(glitch.limit, bears);
                                glitch.from = GlitchLimit::table;
                            });
        if (glitch.from == GlitchLimit::table && std::isfinite(glitch.limit))
            return;
        const liberty::CompiledPin *lib = delays_.lib_pin(pin, mm);
        if (const auto &curve = lib ? lib->hyperbolic_noise[static_cast<std::size_t>(glitch.region)] : std::nullopt)
        {
            glitch.from = GlitchLimit::curve;
            // Narrower ones do nothing however high they are.
            glitch.limit = glitch.width > curve->width ? curve->height + curve->area / (glitch.width - curve->width) : std::numeric_limits<double>::infinity();
            return;
        }
        double volts = supply(pin, mm);
        if (!(volts > 0))
            volts = rail(n_.pins()[pin].net, mm);
        glitch.from = GlitchLimit::option;
        glitch.limit = glitch_options_.min_height * volts;
    }

    Result<GlitchCalculator::Net> GlitchCalculator::net(Index net) const
    {
        Net out;
        const auto &arcs = windows_.arrivals().clocks().network().arcs_ptr();
        for (const Index pin : n_.nets()[net].pins)
        {
            if (!n_.pins()[pin].drives())
                continue;
            const VertexId driver = graph_.vertex(pin, true);
            for (const NoiseRegion region : noise_regions)
            {
                if (!(glitch_options_.regions >> static_cast<int>(region) & 1))
                    continue;
                const std::size_t first = out.glitches.size();
                for (const int mm : analyses())
                {
                    const auto rc = network(net, mm);
                    if (!rc)
                        continue;
                    const std::vector<Load> all = loads(driver, *rc);
                    const auto solved = solve(driver, mm, region, all);
                    if (!solved)
                        return std::unexpected(solved.error());
                    out.unheld = out.unheld || (solved->disturbed && !solved->holding);
                    for (std::size_t k = 0; k < solved->glitches.size(); ++k)
                    {
                        Glitch one{.edge = all[k].edge, .region = region, .height = solved->glitches[k].height, .width = solved->glitches[k].width};
                        if (!(one.height > 0) || (arcs && arcs->off(graph_.edges()[one.edge].to)))
                            continue;
                        limit(one, mm);
                        const auto before = std::ranges::find(out.glitches.begin() + static_cast<std::ptrdiff_t>(first), out.glitches.end(), one.edge, &Glitch::edge);
                        if (before == out.glitches.end())
                            out.glitches.push_back(one);
                        else if (one.slack() < before->slack())
                            *before = one;
                    }
                }
            }
        }
        return out;
    }

    Result<GlitchDetail> GlitchCalculator::detail(const Glitch &glitch) const
    {
        const VertexId driver = graph_.edges()[glitch.edge].from;
        const Index net = n_.pins()[graph_.vertices()[driver].pin].net;
        GlitchDetail out{.glitch = glitch};
        for (const int mm : analyses())
        {
            const auto rc = network(net, mm);
            if (!rc)
                continue;
            // With every load: the solver's steps depend on them all.
            const std::vector<Load> all = loads(driver, *rc);
            const auto solved = solve(driver, mm, glitch.region, all);
            if (!solved)
                return std::unexpected(solved.error());
            const auto k = static_cast<std::size_t>(std::ranges::find(all, glitch.edge, &Load::edge) - all.begin());
            // Which analysis it was: the same is worked out again.
            if (k >= solved->glitches.size() || solved->glitches[k].height != glitch.height || solved->glitches[k].width != glitch.width)
                continue;
            out.mm = mm;
            out.holding = *solved->holding;
            const Neighbours &n = solved->neighbours;
            const CombinedGlitch &together = solved->glitches[k];
            for (std::size_t i = 0; i < n.aggressors.size(); ++i)
                out.neighbours.push_back({n.aggressors[i].net, n.aggressors[i].farads, n.ramps[i], solved->pulses[i][k].peak * n.swings[i], together.parts[i], n.swings[i],
                                          together.starts[i], n.aggressors[i].couplings});
            break;
        }
        return out;
    }

    Glitches::Glitches(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals, std::shared_ptr<const parasitics::ParasiticCache> parasitics,
                       Exclusions exclusions, const GlitchOptions &options)
        : arrivals_(std::move(arrivals)), parasitics_(std::move(parasitics)), exclusions_(std::move(exclusions)),
          calculator_(root, arrivals_, *parasitics_, exclusions_, options)
    {
    }

    Result<std::shared_ptr<const Glitches>> Glitches::run(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals,
                                                          std::shared_ptr<const parasitics::ParasiticCache> parasitics, Exclusions exclusions,
                                                          const GlitchOptions &options, util::Executor *executor)
    {
        const std::size_t nets = arrivals->graph().netlist().nets().size();
        const std::shared_ptr<Glitches> out(new Glitches(root, std::move(arrivals), std::move(parasitics), std::move(exclusions), options));
        std::vector<GlitchCalculator::Net> each(nets);
        std::vector<std::optional<Error>> errors(nets);
        const auto body = [&](std::size_t begin, std::size_t end)
        {
            for (std::size_t i = begin; i < end; ++i)
                if (auto one = out->calculator_.net(static_cast<Index>(i)))
                    each[i] = std::move(*one);
                else
                    errors[i] = one.error();
        };
        if (executor)
            executor->parallel_for(nets, 16, body);
        else
            body(0, nets);
        for (const auto &error : errors)
            if (error)
                return std::unexpected(*error);
        for (std::size_t i = 0; i < nets; ++i)
        {
            out->all_.insert(out->all_.end(), each[i].glitches.begin(), each[i].glitches.end());
            if (each[i].unheld)
                out->unheld_.push_back(static_cast<Index>(i));
        }
        return out;
    }
}
