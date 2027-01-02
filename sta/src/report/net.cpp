#include "report/net.hpp"

#include "report/request.hpp"
#include "report/table.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <numeric>
#include <optional>
#include <vector>

namespace sta::report
{
    using delaycalc::early;
    using delaycalc::fall;
    using delaycalc::late;
    using delaycalc::rise;
    using graph::EdgeId;
    using graph::VertexId;
    using netlist::Index;
    using util::Quantity;

    Result<std::string> net(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        static const sdc::ArgSpec spec = request_spec({}, {{.name = "nets", .type = sdc::ArgType::objects, .required = true}});
        const auto r = request(engine, view, spec, "sta_net", args);
        if (!r)
            return std::unexpected(r.error());
        const netlist::FlatNetlist &n = *r->netlist;
        const auto named = name_objects(view, n, r->scenarios, "nets", r->args.list("nets"), true);
        if (!named)
            return std::unexpected(named.error());
        if (!named->targets.instances.empty())
            return fail("STA-RPT-003", "nets: name nets, or pins on them");
        std::vector<Index> nets = named->targets.nets;
        for (const Index pin : named->targets.pins)
        {
            if (n.pins()[pin].net == netlist::none)
                return fail("STA-RPT-003", std::format("nets: {} isn't connected", n.pin_name(pin)));
            nets.push_back(n.pins()[pin].net);
        }
        const auto cells = engine.leaf_cells(view);
        if (!cells)
            return std::unexpected(cells.error());
        const auto parasitics = engine.parasitics(view);
        if (!parasitics)
            return std::unexpected(parasitics.error());
        const le::Root &root = view.root();

        std::string out = r->header("sta_net", args, date,
                                    std::format("times in {}, loads in {}, resistances in {}", r->units.name(Quantity::time), r->units.name(Quantity::capacitance), r->units.name(Quantity::resistance)));
        const auto cap = [&](double x) { return r->value(x, Quantity::capacitance); };
        for (std::size_t s = 0; s < r->scenarios.size(); ++s)
        {
            const auto calculated = engine.delay_calc(view, r->scenarios[s]);
            if (!calculated)
                return fail(calculated.error().id, std::format("scenario {}: {}", r->names[s], calculated.error().text));
            const delaycalc::DelayCalc &d = **calculated;
            const graph::TimingGraph &graph = d.graph();
            for (const Index net : nets)
            {
                const netlist::FlatNet &data = n.nets()[net];
                std::vector<Index> drivers, loads;
                for (const Index p : data.pins)
                {
                    if (n.pins()[p].drives())
                        drivers.push_back(p);
                    if (n.pins()[p].loads())
                        loads.push_back(p);
                }
                const std::string title = std::format("Net {}{}", data.name, Request::in(r->names[s], r->scenarios.size()));
                const std::string also = data.aliases.empty() ? "" : ", also " + few(data.aliases);

                // What it is made of, early and late.
                Table made({{.title = "Late", .number = true, .min_width = 6}, {.title = "Early", .number = true, .min_width = 6}, {.title = "Of the net"}});
                made.section(title + also);
                std::array<std::string, 2> rc;
                std::array<double, 2> coupled{}, ohms{};
                for (const int mm : {early, late})
                {
                    const auto network = d.rc_corner(mm) ? (*parasitics)->find(net, *d.rc_corner(mm)) : nullptr;
                    if (!network)
                    {
                        rc[static_cast<std::size_t>(mm)] = "none";
                        continue;
                    }
                    const le::NetParasiticsData *object = root.get_net_parasitics(network->id);
                    rc[static_cast<std::size_t>(mm)] = object && !object->source.empty() ? object->source : "parasitics";
                    for (const parasitics::Coupling &c : network->couplings)
                        coupled[static_cast<std::size_t>(mm)] += c.farads * network->scales.cc;
                    ohms[static_cast<std::size_t>(mm)] = network->reduced_only() ? network->reduced->r
                                                                                 : std::accumulate(network->res_ohms.begin(), network->res_ohms.end(), 0.0) * network->scales.r;
                }
                const auto worst = [](int mm, double a, double b) { return mm == late ? std::max(a, b) : std::min(a, b); };
                const auto row = [&](auto value, const char *what) { made.row({value(late), value(early), what}); };
                const auto wire = [&](int mm) { return worst(mm, d.wire_capacitance(net, mm, rise), d.wire_capacitance(net, mm, fall)); };
                const auto total = [&](int mm) { return worst(mm, d.net_capacitance(net, mm, rise), d.net_capacitance(net, mm, fall)); };
                row([&](int mm) { return cap(wire(mm)); }, "wire capacitance");
                if (coupled[0] != 0 || coupled[1] != 0)
                    row([&](int mm) { return cap(coupled[static_cast<std::size_t>(mm)]); }, "of that to other nets, before the coupling factor");
                row([&](int mm) { return cap(total(mm)); }, "capacitance with its pins and ports");
                row([&](int mm) { return r->value(ohms[static_cast<std::size_t>(mm)], Quantity::resistance); }, "resistance of all its segments");
                out += made.text();
                out.pop_back();
                const auto given = [&](int mm) { return d.wire_given(net, mm, rise) || d.wire_given(net, mm, fall); };
                out += rc[early] == rc[late] ? std::format("RC from: {}\n", rc[late]) : std::format("RC from: {} late, {} early\n", rc[late], rc[early]);
                if (given(early) || given(late))
                    out += "A set_load on the net replaces it\n";
                if (d.ideal(net))
                    out += "The net is ideal: it delays nothing\n";
                out += std::format("Drivers {}, loads {}, fanout {}\n\n", drivers.size(), loads.size(), d.fanout(net));

                Table pins({{.title = "Rise", .number = true, .min_width = 6},
                            {.title = "Fall", .number = true, .min_width = 6},
                            {.title = "Slew rise", .number = true},
                            {.title = "Slew fall", .number = true},
                            {.title = "Capacitance", .number = true},
                            {.title = "Cell"},
                            {.title = "Pin"}});
                const delaycalc::Thresholds &measure = d.transition_measure();
                const auto cell = [&](Index p)
                {
                    if (n.pins()[p].is_port())
                        return std::string("port");
                    const le::liberty::CompiledCell *c = (*cells)->leaves[n.pins()[p].instance].cell;
                    return c ? c->name : std::string("black box");
                };
                for (const int mm : {late, early})
                {
                    const char *side = mm == late ? "Late" : "Early";
                    const auto add = [&](VertexId v, Index p, std::optional<EdgeId> edge)
                    {
                        std::vector<std::string> row;
                        for (const int rf : {rise, fall})
                            row.push_back(!edge ? "" : r->time(d.edge(*edge).delay[mm][rf][rf]));
                        for (const int rf : {rise, fall})
                            row.push_back(r->time(measure.to_table(d.slew(v, mm, rf), rf)));
                        row.push_back(cap(worst(mm, d.pin_capacitance(p, mm, rise), d.pin_capacitance(p, mm, fall))));
                        row.push_back(cell(p));
                        row.push_back(n.pin_name(p));
                        pins.row(std::move(row));
                    };
                    pins.section(std::string(side) + ", drivers");
                    for (const Index p : drivers)
                        add(graph.vertex(p, true), p, std::nullopt);
                    if (drivers.empty())
                    {
                        pins.section(std::string(side) + ", loads");
                        for (const Index p : loads)
                            add(graph.vertex(p, false), p, std::nullopt);
                    }
                    for (const Index driver : drivers)
                    {
                        pins.section(std::string(side) + ", wire delay to the loads" + (drivers.size() > 1 ? " from " + n.pin_name(driver) : ""));
                        graph.for_each_out(graph.vertex(driver, true),
                                           [&](EdgeId e)
                                           {
                                               if (graph.edges()[e].kind == graph::EdgeKind::net)
                                                   add(graph.edges()[e].to, graph.vertices()[graph.edges()[e].to].pin, e);
                                           });
                    }
                }
                out += pins.text();
            }
        }
        return out;
    }
}
