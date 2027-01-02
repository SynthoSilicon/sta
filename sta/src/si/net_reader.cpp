#include "si/net_reader.hpp"

#include <algorithm>
#include <format>
#include <optional>

namespace sta::si
{
    using namespace delaycalc;
    using graph::EdgeId;
    using graph::VertexId;
    using netlist::Index;

    NetReader::NetReader(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals,
                         const parasitics::ParasiticCache &parasitics, const Exclusions &exclusions, const CrosstalkOptions &options)
        : parasitics_(parasitics), exclusions_(exclusions), options_(options), windows_(root, std::move(arrivals), options.windows),
          delays_(*windows_.arrivals().clocks().delays_ptr()), graph_(delays_.graph()), n_(graph_.netlist())
    {
    }

    std::shared_ptr<const parasitics::NetRc> NetReader::network(Index net, int mm) const
    {
        const auto corner = delays_.rc_corner(mm);
        return corner && net != netlist::none ? parasitics_.find(net, *corner) : nullptr;
    }

    std::vector<NetReader::Load> NetReader::loads(VertexId driver, const parasitics::NetRc &rc) const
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

    std::vector<double> NetReader::capacitances(Index driver, const parasitics::NetRc &rc, int mm, int rf) const
    {
        std::vector<double> caps = rc.ground_caps(1.0);
        if (rc.reduced_only())
        {
            double couplings = 0;
            for (double c : caps)
                couplings += c;
            caps = {rc.reduced->c_near, rc.reduced->c_far + couplings};
        }
        for (const Index p : n_.nets()[n_.pins()[driver].net].pins)
            if (const auto node = rc.reduced_only() ? std::optional(p == driver ? 0u : 1u) : rc.node_of(p))
                caps[*node] += (p == driver ? 0.0 : delays_.pin_capacitance(p, mm, rf)) + delays_.port_wire_capacitance(p, mm, rf);
        return caps;
    }

    namespace
    {
        std::unexpected<Error> on_net(const netlist::FlatNet &net, const Error &error) { return fail(error.id, std::format("crosstalk on net {}: {}", net.name, error.text)); }
    }

    Result<VictimSolver> NetReader::solver(Index driver, const parasitics::NetRc &rc, std::span<const double> caps, double ohms) const
    {
        const netlist::FlatNet &net = n_.nets()[n_.pins()[driver].net];
        const std::uint32_t near[] = {0}, far[] = {1};
        const double between[] = {rc.reduced_only() ? rc.reduced->r : 0.0}; // scaled already
        const parasitics::Resistors wire = rc.reduced_only() ? parasitics::Resistors{.a = near, .b = far, .ohms = between}
                                                             : parasitics::Resistors{.a = rc.res_a, .b = rc.res_b, .ohms = rc.res_ohms, .scale = rc.scales.r};
        const auto at = rc.reduced_only() ? std::optional(0u) : rc.node_of(driver);
        if (!at)
            return fail("STA-DLY-006", std::format("the RC of net {} has no node for {}", net.name, n_.pin_name(driver)));
        auto out = VictimSolver::of({.node_count = static_cast<std::uint32_t>(caps.size()), .resistors = wire, .caps = caps, .driver = *at, .driver_ohms = ohms});
        if (!out)
            return on_net(net, out.error());
        return out;
    }

    Result<std::vector<Pulse>> NetReader::noise(const VictimSolver &solver, const parasitics::NetRc &rc, Aggressor &aggressor, double ramp, std::span<const Load> loads) const
    {
        if (rc.reduced_only())
            for (Injection &c : aggressor.couplings)
                c.node = 1;
        std::vector<std::uint32_t> receivers;
        for (const Load &load : loads)
            receivers.push_back(load.node);
        auto out = solver.noise(aggressor.couplings, ramp, receivers);
        if (!out)
            return on_net(n_.nets()[rc.net], out.error());
        return out;
    }

    double NetReader::supply(Index pin, int mm) const
    {
        const le::liberty::CompiledPin *lib = delays_.lib_pin(pin, mm);
        if (!lib)
            return 0;
        const Index instance = n_.pins()[pin].instance;
        const graph::CornerBinding &binding = delays_.binding(mm);
        const le::liberty::CompiledCell &cell = *binding.cells[instance];
        return cell.rail_voltage(*lib, true).value_or(binding.libraries[instance]->data().nom_voltage) - cell.rail_voltage(*lib, false).value_or(0.0);
    }

    double NetReader::swing(Index net, int mm) const
    {
        for (const Index pin : n_.nets()[net].pins)
            if (n_.pins()[pin].drives())
                if (const double volts = supply(pin, mm); volts > 0)
                    return volts;
        return 0;
    }

    double NetReader::sharpest(Index net, int rf) const
    {
        double out = 0;
        for (const Index pin : n_.nets()[net].pins)
            for (const int mm : {early, late})
                if (n_.pins()[pin].drives())
                    if (const double slew = delays_.slew(graph_.vertex(pin, true), mm, rf); slew > 0 && (out == 0 || slew < out))
                        out = slew;
        return out;
    }
}
