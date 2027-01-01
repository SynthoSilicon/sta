#include "delaycalc/what_if.hpp"

#include "delaycalc/edge_timing.hpp"
#include "delaycalc/rc_view.hpp"

#include <algorithm>
#include <format>
#include <unordered_set>
#include <utility>

namespace sta::delaycalc
{
    using graph::EdgeId;
    using graph::EdgeKind;
    using graph::VertexId;
    using netlist::Index;

    Result<WhatIf> WhatIf::run(const le::Root &root, const DelayCalc &base, const parasitics::ParasiticCache &rc, OtherCell other,
                               const std::function<bool(VertexId)> &frozen)
    {
        WhatIf out(base, std::move(other));
        for (int mm : {early, late})
            out.thresholds_[mm] = Thresholds::of(out.other_.library[mm]);
        const graph::TimingGraph &graph = base.graph();
        const netlist::FlatNetlist &n = graph.netlist();
        std::unordered_set<VertexId> seen;
        const auto add = [&](VertexId v)
        {
            if (v != graph::none && !frozen(v) && seen.insert(v).second)
                out.order_.push_back(v);
        };
        // The leaf's nets, from what drives them to what they lead to.
        std::vector<Index> nets;
        std::vector<VertexId> drivers;
        const netlist::FlatInstance &leaf = n.instances()[out.other_.instance];
        for (Index pin = leaf.first_pin; pin < leaf.first_pin + leaf.pin_count; ++pin)
        {
            if (graph.vertex(pin, true) != graph::none && n.pins()[pin].drives())
                add(graph.vertex(pin, true));
            if (const Index net = n.pins()[pin].net; net != netlist::none && std::ranges::find(nets, net) == nets.end())
                nets.push_back(net);
        }
        for (const Index net : nets)
            for (const Index pin : n.nets()[net].pins)
                if (n.pins()[pin].drives())
                    if (const VertexId v = graph.vertex(pin, true); v != graph::none && !frozen(v))
                    {
                        add(v);
                        drivers.push_back(v);
                    }
        for (const VertexId driver : drivers)
            graph.for_each_out(driver,
                               [&](EdgeId e)
                               {
                                   if (graph.edges()[e].kind != EdgeKind::net)
                                       return;
                                   const VertexId load = graph.edges()[e].to;
                                   add(load);
                                   if (!frozen(load))
                                       graph.for_each_out(load, [&](EdgeId through) { add(graph.edges()[through].to); });
                               });
        std::ranges::sort(out.order_, {}, [&](VertexId v) { return std::pair(graph.level(v), v); });
        for (const VertexId driver : drivers)
            if (auto done = out.reduce(rc, driver); !done)
                return std::unexpected(done.error());
        for (const VertexId v : out.order_)
        {
            const graph::Vertex &vertex = graph.vertices()[v];
            if (n.pins()[vertex.pin].is_port() && vertex.drives)
                out.drive_port(root, vertex.pin);
            out.time(v);
        }
        return out;
    }

    double WhatIf::pin_capacitance(Index pin, int mm, int rf) const
    {
        if (graph().netlist().pins()[pin].instance != other_.instance)
            return base_->pin_capacitance(pin, mm, rf);
        const le::liberty::CompiledPin *lib = lib_pin(pin, mm);
        return !lib ? 0.0 : rf == rise ? lib->rise_capacitance : lib->fall_capacitance;
    }

    const le::liberty::CompiledPin *WhatIf::lib_pin(Index pin, int mm) const
    {
        const netlist::FlatPin &p = graph().netlist().pins()[pin];
        if (p.instance != other_.instance)
            return base_->lib_pin(pin, mm);
        const int index = other_.cell[mm]->pin(p.name);
        return index < 0 ? nullptr : &other_.cell[mm]->pins[static_cast<std::size_t>(index)];
    }

    // As Calculator::net_load() and Calculator::reduce().
    Result<void> WhatIf::reduce(const parasitics::ParasiticCache &rc, VertexId driver)
    {
        const netlist::FlatNetlist &n = graph().netlist();
        const Index driving = graph().vertices()[driver].pin, net = n.pins()[driving].net;
        const std::vector<Index> &pins = n.nets()[net].pins;
        Wire &wire = wires_[driver];
        const auto given = base_->read_.net_loads.find(net);
        for (int mm : {early, late})
        {
            std::shared_ptr<const parasitics::NetRc> network;
            if (base_->rc_corner(mm) && !base_->ideal(net))
                network = rc.find(net, *base_->rc_corner(mm));
            for (int rf : {rise, fall})
            {
                const bool set = given != base_->read_.net_loads.end() && given->second.set[mm][rf];
                if (!network || !RcView::resistive(*network) || set)
                {
                    double before = 0, after = 0;
                    for (const Index pin : pins)
                    {
                        before += base_->pin_capacitance(pin, mm, rf);
                        after += pin_capacitance(pin, mm, rf);
                    }
                    double more = after - before;
                    if (set && given->second.subtract[mm][rf]) // the pins are in the load that is set
                        more = std::max(given->second.value[mm][rf], after) - std::max(given->second.value[mm][rf], before);
                    const double own = pin_capacitance(driving, mm, rf) - base_->pin_capacitance(driving, mm, rf);
                    wire.pi[mm][rf] = {.c_near = std::max(0.0, base_->load(driver, mm, rf) + more - own)};
                    continue;
                }
                const RcView view{*network, driving};
                std::vector<double> caps = view.wire_caps(options().coupling_factor);
                for (const Index pin : pins)
                {
                    const auto node = view.node(pin);
                    if (!node)
                        return fail("STA-DLY-006", std::format("the RC of net {} has no node for {}", n.nets()[net].name, n.pin_name(pin)));
                    if (pin != driving)
                        caps[*node] += pin_capacitance(pin, mm, rf);
                    if (n.pins()[pin].is_port())
                        caps[*node] += base_->port_wire_capacitance(pin, mm, rf);
                }
                auto moments = view.moments(*view.node(driving), caps);
                if (!moments)
                    return fail(moments.error().id, std::format("the RC of net {}: {}", n.nets()[net].name, moments.error().text));
                wire.resistive[mm][rf] = true;
                wire.pi[mm][rf] = parasitics::pi_model(parasitics::admittance(*moments, caps));
                graph().for_each_out(driver,
                                     [&](EdgeId e)
                                     {
                                         if (graph().edges()[e].kind != EdgeKind::net)
                                             return;
                                         const std::uint32_t k = *view.node(graph().vertices()[graph().edges()[e].to].pin);
                                         moments_[e][mm][rf] = {moments->m1[k], moments->m2[k], moments->m3[k]};
                                     });
            }
        }
        return {};
    }

    // A set_driving_cell -clock keeps its timing.
    void WhatIf::drive_port(const le::Root &root, Index port)
    {
        const PortDrive *drive = base_->drive(port);
        if (!drive)
            return;
        PortDrive now = *drive;
        const VertexId v = graph().vertex(port, true);
        for (int mm : {early, late})
            for (int rf : {rise, fall})
                if (drive->kind[mm][rf] == DriveKind::resistance)
                {
                    // Both are the resistance times the load.
                    if (const double load = base_->load(v, mm, rf); load > 0)
                    {
                        const auto lumped = [](const parasitics::PiModel &pi) { return pi.c_near + pi.c_far; };
                        const double more = lumped(driver_load(v, mm, rf)) - lumped(base_->driver_load(v, mm, rf));
                        now.delay[mm][rf] += drive->delay[mm][rf] / load * more;
                        now.slew[mm][rf] += drive->slew[mm][rf] / load * more;
                    }
                }
                else if (drive->kind[mm][rf] == DriveKind::driving_cell)
                    if (const le::StaDrivingCellData *d = root.get_sta_driving_cell(drive->cell[mm][rf]))
                        if (const auto driver = driving_pin(*d, base_->libraries_))
                        {
                            const DrivingCellTiming t = driving_cell_timing(*this, *d, *driver, v, mm, rf,
                                                                            [&](const le::liberty::CompiledArc &arc, const Thresholds &th, int in_rf, double input, const LoadedArcDelay &r)
                                                                            { return mean_shift(arc, th, mm, in_rf, rf, input, r); });
                            if (t.delay == t.delay)
                            {
                                now.delay[mm][rf] = t.delay;
                                now.slew[mm][rf] = t.slew;
                            }
                        }
        drives_[port] = now;
    }

    double WhatIf::more_drive_delay(Index port, std::string_view clock, bool clock_fall, int mm, int rf) const
    {
        const auto now = drives_.find(port);
        const PortDrive *used = base_->drive_for(port, clock, clock_fall, mm, rf);
        return now == drives_.end() || used != base_->drive(port) ? 0.0 : now->second.delay[mm][rf] - used->delay[mm][rf];
    }

    double WhatIf::mean_shift(const le::liberty::CompiledArc &arc, const Thresholds &th, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay &r) const
    {
        return options().moments ? arc_variation(arc, th, mm, in_rf, out_rf, slew, r, nullptr, true).shift : 0.0;
    }

    // As Calculator::vertex().
    void WhatIf::time(VertexId v)
    {
        Cases s, unlikely;
        for (Cases *cases : {&s, &unlikely})
            for (auto &mm : *cases)
                mm.fill(no_value);
        const Index pin = graph().vertices()[v].pin;
        WaveChoice choice;
        const bool waves = options().currents && graph().vertices()[v].drives;
        const auto vary = [this](const le::liberty::CompiledArc &arc, const Thresholds &th, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay &r)
        { return mean_shift(arc, th, mm, in_rf, out_rf, slew, r); };
        graph().for_each_in(v,
                            [&](EdgeId e)
                            {
                                const graph::Edge &edge = graph().edges()[e];
                                if (!edge.latch_d_q && !graph().is_delay_edge(e))
                                    return;
                                const std::uint8_t passing = base_->passes(e);
                                if (!passing)
                                    return;
                                EdgeWaves of_edge;
                                const EdgeTiming t = edge_timing(*this, e, passing, options().moments ? &vary : nullptr, waves ? &of_edge : nullptr);
                                edges_[e] = t;
                                if (edge.latch_d_q)
                                    return;
                                for (int mm : {early, late})
                                    for (int i : {rise, fall})
                                        for (int o : {rise, fall})
                                            merge((base_->happens_[edge.from] >> (2 * mm + i) & 1 ? s : unlikely)[mm][o], t.slew[mm][i][o], mm);
                                if (waves)
                                    choice.add(t, of_edge, base_->happens_[edge.from]);
                            });
        const auto drive = drives_.find(pin);
        const netlist::FlatPin &p = graph().netlist().pins()[pin];
        const bool ideal = p.net != netlist::none && base_->ideal(p.net);
        for (int mm : {early, late})
            for (int rf : {rise, fall})
            {
                double &to = s[mm][rf];
                const double before = base_->slew(v, mm, rf);
                if (to != to)
                    to = unlikely[mm][rf];
                if (graph().vertices()[v].drives && p.is_port())
                    to = drive != drives_.end() && !base_->read_.launches.contains(pin) && drive->second.kind[mm][rf] != DriveKind::none ? drive->second.slew[mm][rf] : before;
                // Given, or nothing gives it one.
                if (to != to || ideal || (overrides() && overrides()->transition(v, mm, rf) == overrides()->transition(v, mm, rf)))
                    to = before;
            }
        slews_[v] = s;
        if (waves)
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    waves_[v][mm][rf] = choice.of(s[mm][rf], mm, rf);
    }

    const le::liberty::CompiledArc *WhatIf::arc(EdgeId e, int mm) const
    {
        const graph::Edge &edge = graph().edges()[e];
        if (edge.kind != EdgeKind::cell || graph().netlist().pins()[graph().vertices()[edge.from].pin].instance != other_.instance)
            return base_->arc(e, mm);
        const int index = base_->binding(mm).edge_arc(e);
        return index < 0 ? nullptr : &other_.cell[mm]->arcs[static_cast<std::size_t>(index)];
    }

    const le::liberty::CompiledArc *WhatIf::check_arc(std::uint32_t check, int mm) const
    {
        const netlist::Index instance = graph().checks()[check].instance;
        const int index = base_->binding(mm).check_arc(check);
        if (index < 0)
            return nullptr;
        const le::liberty::CompiledCell *cell = instance == other_.instance ? other_.cell[mm] : base_->binding(mm).cells[instance];
        return &cell->arcs[static_cast<std::size_t>(index)];
    }

    parasitics::PiModel WhatIf::driver_load(VertexId driver, int mm, int rf) const
    {
        const auto it = wires_.find(driver);
        return it == wires_.end() ? base_->driver_load(driver, mm, rf) : it->second.pi[mm][rf];
    }

    const WireMoments *WhatIf::wire(EdgeId e, int mm, int rf) const
    {
        const auto it = wires_.find(graph().edges()[e].from);
        if (it == wires_.end())
            return base_->wire(e, mm, rf);
        return it->second.resistive[mm][rf] ? &moments_.at(e)[mm][rf] : nullptr;
    }

    WireModel WhatIf::wire_model(EdgeId e, int mm, int rf) const
    {
        const WireMoments *at = wire(e, mm, rf);
        return !at ? WireModel{} : options().elmore ? WireModel::elmore(at->m1) : WireModel::of(*at);
    }

    const Wave *WhatIf::wave(VertexId driver, int mm, int rf) const
    {
        const auto it = waves_.find(driver);
        if (it == waves_.end())
            return base_->wave(driver, mm, rf);
        const auto wire = wires_.find(driver);
        const bool resistive = wire == wires_.end() ? base_->driver_load(driver, mm, rf).r > 0 : wire->second.resistive[mm][rf];
        return resistive && it->second[mm][rf].given ? &it->second[mm][rf] : nullptr;
    }
}
