#include "report/path_names.hpp"

namespace sta::report
{
    using graph::VertexId;
    using search::CheckKind;

    std::string PathNames::check_name(const search::Check &c) const
    {
        switch (c.kind)
        {
        case CheckKind::setup:
            return gates_clock(c) ? "clock gating setup" : "setup";
        case CheckKind::hold:
            return gates_clock(c) ? "clock gating hold" : "hold";
        case CheckKind::recovery:
            return "recovery";
        case CheckKind::removal:
            return "removal";
        case CheckKind::data_setup:
            return "data setup";
        case CheckKind::data_hold:
            return "data hold";
        case CheckKind::nochange_setup:
            return "no-change setup";
        case CheckKind::nochange_hold:
            return "no-change hold";
        case CheckKind::output:
            break;
        }
        return check_side(c.mm);
    }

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
        const liberty::CompiledCell *c = leaves_.leaves[p.instance].cell;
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

    // An integrated clock-gating cell's, or (without a library check) a plain gate's.
    bool LiveNames::gates_clock(const search::Check &check) const
    {
        if (check.check == graph::none)
            return true;
        const netlist::FlatPin &p = flat(check.endpoint);
        const liberty::CompiledCell *c = p.is_port() ? nullptr : netlist().instances()[p.instance].shape;
        return c && c->is_clock_gate;
    }
}
