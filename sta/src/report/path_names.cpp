#include "report/path_names.hpp"

#include <utility>

namespace sta::report
{
    using graph::VertexId;

    LiveNames::LiveNames(const search::Slacks &slacks)
        : slacks_(slacks), leaves_(*slacks.inputs().binding[delaycalc::late]->leaves), network_(slacks.arrivals().clocks().network()), graph_(network_.graph())
    {
    }

    const netlist::FlatNetlist &LiveNames::netlist() const { return graph_.netlist(); }
    const netlist::FlatPin &LiveNames::flat(VertexId v) const { return netlist().pins()[graph_.vertices()[v].pin]; }
    std::string LiveNames::name(VertexId v) const { return netlist().pin_name(graph_.vertices()[v].pin); }
    std::string LiveNames::pin(VertexId v) const { return flat(v).name; }

    std::string LiveNames::reference(VertexId v) const
    {
        const netlist::FlatPin &p = flat(v);
        if (p.is_port())
            return "";
        const le::liberty::CompiledCell *c = leaves_.leaves[p.instance].cell;
        return c ? c->name : "black box";
    }

    std::string LiveNames::net(VertexId v) const
    {
        const netlist::Index net = flat(v).net;
        return net == netlist::none ? "" : netlist().nets()[net].name;
    }

    bool LiveNames::drives(VertexId v) const { return graph_.vertices()[v].drives && flat(v).net != netlist::none; }
    bool LiveNames::through_cell(const search::PathPoint &p) const { return p.edge != graph::none && graph_.edges()[p.edge].kind == graph::EdgeKind::cell; }
    std::string LiveNames::clock(int c) const { return network_.clocks()[static_cast<std::size_t>(c)].name; }
    double LiveNames::period(int c) const { return network_.clocks()[static_cast<std::size_t>(c)].period; }

    bool LiveNames::overridden(const search::Check &check) const
    {
        const delaycalc::Overrides *overrides = slacks_.arrivals().clocks().delays_ptr()->overrides();
        const delaycalc::Overrides::Given *given = check.check != graph::none && overrides ? overrides->check(check.check) : nullptr;
        return given && given->any(check.mm, check.rf);
    }

    NamedPulse named(const search::Slacks &slacks, std::shared_ptr<const LiveNames> names, const search::PulseCheck &check, bool ways)
    {
        const netlist::FlatNetlist &n = names->netlist();
        NamedPulse out{.check = check,
                       .start = n.pin_name(check.kind == search::PulseKind::skew ? check.from : check.pin),
                       .end = n.pin_name(check.pin),
                       .limit_cell = check.source == search::PulseSource::cell ? n.instances()[check.on].name : ""};
        if (ways)
            out.ways = search::pulse_ways(slacks, check);
        out.names = std::move(names);
        return out;
    }
}
