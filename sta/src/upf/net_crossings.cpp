#include "upf/net_crossings.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>

namespace sta::power
{
    namespace
    {
        constexpr double same_volts = 1e-3 + 1e-9;
        bool same(double a, double b) { return std::abs(a - b) <= same_volts; }

        // A level shifter whose input has the supply of its output: it is made for a lower swing
        // there, and characterized with it.
        bool takes_any_swing(const Supplies &supplies, Index pin)
        {
            const netlist::FlatPin &at = supplies.netlist()->pins()[pin];
            const le::liberty::CompiledCell *cell = at.is_port() ? nullptr : supplies.cells()->leaves[at.instance].cell;
            if (!cell || !cell->is_level_shifter || at.lib_pin < 0)
                return false;
            const int power = cell->pins[static_cast<std::size_t>(at.lib_pin)].power_pin;
            return std::ranges::any_of(cell->pins, [&](const le::liberty::CompiledPin &one) { return one.direction == le::LibertyPinDirection::OUTPUT && one.power_pin == power; });
        }
    }

    std::vector<graph::NetCrossing> net_crossings(const graph::TimingGraph &graph, const Supplies &supplies, std::span<const SupplyVoltage> volts, bool late,
                                                  const VoltageExceptions &exceptions, util::Executor &executor)
    {
        const auto of = [&](Index supply) { return supply == none ? std::optional<double>() : volts[supply].volts[late]; };
        // With a ground and one other voltage nothing can cross.
        std::set<double> different;
        for (const SupplyVoltage &one : volts)
            if (const auto v = one.volts[late])
                different.insert(*v);
        if (different.size() < 2 || (different.size() == 2 && *different.begin() == 0))
            return {};

        const auto between = [&](graph::EdgeId e) -> std::optional<graph::NetCrossing>
        {
            const graph::Edge &edge = graph.edges()[e];
            if (edge.removed || edge.kind != graph::EdgeKind::net)
                return std::nullopt;
            const Rails driver = supplies.rails(graph.vertices()[edge.from].pin), load = supplies.rails(graph.vertices()[edge.to].pin);
            if (driver == load)
                return std::nullopt;
            const auto high = of(driver.power), theirs = of(load.power);
            if (!high || !theirs)
                return std::nullopt;
            const auto ground = of(driver.ground), other = of(load.ground);
            const double low = ground ? *ground : other.value_or(0), from = other ? *other : low;
            if ((same(*high, *theirs) && same(low, from)) || !(*high > low) || !(*theirs > from))
                return std::nullopt;
            if (takes_any_swing(supplies, graph.vertices()[edge.to].pin))
                return std::nullopt;
            const auto named = [&](graph::VertexId v)
            {
                const netlist::FlatPin &pin = supplies.netlist()->pins()[graph.vertices()[v].pin];
                return !pin.is_port() && exceptions.covers(pin.instance);
            };
            return graph::NetCrossing{.edge = e, .offset = (from - low) / (*high - low), .ratio = (*theirs - from) / (*high - low), .excepted = named(edge.from) || named(edge.to)};
        };
        return executor.reduce(
            graph.edges().size(), 1 << 16, std::vector<graph::NetCrossing>(),
            [&](std::size_t begin, std::size_t end)
            {
                std::vector<graph::NetCrossing> out;
                for (std::size_t e = begin; e < end; ++e)
                    if (const auto one = between(static_cast<graph::EdgeId>(e)))
                        out.push_back(*one);
                return out;
            },
            [](std::vector<graph::NetCrossing> all, std::vector<graph::NetCrossing> more)
            {
                all.insert(all.end(), more.begin(), more.end());
                return all;
            });
    }
}
