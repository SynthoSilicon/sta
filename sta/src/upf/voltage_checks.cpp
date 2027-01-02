#include "upf/voltage_checks.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>

namespace sta::power
{
    namespace
    {
        using le::liberty::CompiledCell;
        using le::liberty::CompiledPin;
        using graph::EdgeId;
        using graph::VertexId;

        constexpr double same_volts = 1e-3 + 1e-9;

        // Whether `pin` is the data pin of a cell that flags it with `data`, and its enable pin
        // with `enable`: without such flags, every input but the enable.
        bool is_data(const CompiledCell &cell, const CompiledPin &pin, bool CompiledPin::*data, bool CompiledPin::*enable)
        {
            return pin.*data || (!(pin.*enable) && std::ranges::none_of(cell.pins, data));
        }

        class Cells
        {
        public:
            Cells(const graph::TimingGraph &graph, const Supplies &supplies) : graph(graph), supplies(supplies), netlist(*supplies.netlist()) {}

            const graph::TimingGraph &graph;
            const Supplies &supplies;
            const netlist::FlatNetlist &netlist;

            Index pin(VertexId v) const { return graph.vertices()[v].pin; }
            // The cell and library pin of a leaf's pin; nulls for a port or black box.
            std::pair<const CompiledCell *, const CompiledPin *> at(Index pin) const
            {
                const netlist::FlatPin &p = netlist.pins()[pin];
                const CompiledCell *cell = p.is_port() || p.lib_pin < 0 ? nullptr : supplies.cells()->leaves[p.instance].cell;
                return cell ? std::pair(cell, &cell->pins[static_cast<std::size_t>(p.lib_pin)]) : std::pair<const CompiledCell *, const CompiledPin *>();
            }
            bool shifts(Index pin) const
            {
                const auto [cell, of] = at(pin);
                return cell && cell->is_level_shifter && is_data(*cell, *of, &CompiledPin::level_shifter_data_pin, &CompiledPin::level_shifter_enable_pin);
            }
            // An isolation cell's data pin, or that of a level shifter with an enable.
            bool isolates(Index pin) const
            {
                const auto [cell, of] = at(pin);
                if (!cell)
                    return false;
                return ((cell->is_isolation_cell || cell->is_clock_isolation_cell) && is_data(*cell, *of, &CompiledPin::isolation_cell_data_pin, &CompiledPin::isolation_cell_enable_pin)) ||
                       (shifts(pin) && std::ranges::any_of(cell->pins, &CompiledPin::level_shifter_enable_pin));
            }
            template <typename Fn>
            void each_net_edge(Fn fn) const
            {
                for (const graph::Edge &edge : graph.edges())
                    if (!edge.removed && edge.kind == graph::EdgeKind::net)
                        fn(edge);
            }
        };

        // What a cell's outputs are powered by, as an index into its pg_pins; -1 for none.
        int output_power(const CompiledCell &cell)
        {
            for (const CompiledPin &pin : cell.pins)
                if (pin.direction == le::LibertyPinDirection::OUTPUT && pin.power_pin >= 0)
                    return pin.power_pin;
            return -1;
        }

        std::vector<SupplyProblem> listed(std::map<Index, std::string> found)
        {
            std::vector<SupplyProblem> out;
            for (auto &[index, why] : found)
                out.push_back({index, std::move(why)});
            return out;
        }
    }

    ShiftRule ShiftRule::of(const le::Root &root, le::StaModeId mode)
    {
        ShiftRule out;
        if (root.get_sta_mode(mode))
            for (const le::StaLevelShifterRuleId id : root.get_sta_mode_level_shifter_rules(mode))
            {
                const le::StaLevelShifterRuleData &d = *root.get_sta_level_shifter_rule(id);
                out = {.kind = d.rule, .volts = d.threshold_voltage, .percent = d.threshold_percent};
            }
        return out;
    }

    bool ShiftRule::needs(double from, double to) const
    {
        const double most = std::max({volts, percent / 100 * std::abs(from), 0.0});
        if (std::abs(to - from) <= std::max(same_volts, most + 1e-9))
            return false;
        return kind == le::StaLevelShifterRuleKind::ALL || (kind == le::StaLevelShifterRuleKind::LOW_TO_HIGH) == (to > from);
    }

    std::vector<SupplyProblem> missing_level_shifters(const graph::TimingGraph &graph, const Supplies &supplies, std::span<const SupplyVoltage> volts, const ShiftRule &rule)
    {
        const Cells cells(graph, supplies);
        std::map<Index, std::string> out;
        cells.each_net_edge(
            [&](const graph::Edge &edge)
            {
                const Index from = cells.pin(edge.from), to = cells.pin(edge.to);
                const Rails driver = supplies.rails(from), load = supplies.rails(to);
                if (driver == load || cells.shifts(to))
                    return;
                for (const bool ground : {false, true})
                    for (const bool late : {true, false})
                    {
                        const Index a = ground ? driver.ground : driver.power, b = ground ? load.ground : load.power;
                        if (a == none || b == none || !volts[a].volts[late] || !volts[b].volts[late] || !rule.needs(*volts[a].volts[late], *volts[b].volts[late]))
                            continue;
                        out.try_emplace(to, std::format("{} {:g} V ({}), driven by {} at {:g} V ({})", ground ? "ground at" : "at", *volts[b].volts[late], supplies.name(b),
                                                        cells.netlist.pin_name(from), *volts[a].volts[late], supplies.name(a)));
                        return;
                    }
            });
        return listed(std::move(out));
    }

    std::vector<SupplyProblem> wrong_level_shifters(const le::Root &root, const graph::TimingGraph &graph, const Supplies &supplies, std::span<const SupplyVoltage> volts,
                                                    std::span<const le::liberty::CompiledCell *const> timed)
    {
        const Cells cells(graph, supplies);
        const auto of = [&](Index supply, bool late) { return supply == none ? std::optional<double>() : volts[supply].volts[late]; };
        std::map<Index, std::string> out;
        cells.each_net_edge(
            [&](const graph::Edge &edge)
            {
                const Index from = cells.pin(edge.from), to = cells.pin(edge.to);
                if (!cells.shifts(to))
                    return;
                const Index leaf = cells.netlist.pins()[to].instance;
                const auto [cell, pin] = cells.at(to);
                const int power = output_power(*cell);
                // With one supply its input has the driver's voltage.
                const bool single = pin->power_pin == power;
                const Index driver = supplies.rails(from).power, input = supplies.rails(to).power, output = power < 0 ? none : supplies.pg_supply(leaf, static_cast<std::size_t>(power));
                for (const bool late : {true, false})
                {
                    const auto driven = of(driver, late), in = single ? driven : of(input, late), high = of(output, late);
                    std::string why;
                    const auto add = [&](std::string text) { why += (why.empty() ? "" : "; ") + std::move(text); };
                    if (!single && driven && in && std::abs(*driven - *in) > same_volts)
                        add(std::format("{} is at {:g} V ({}), driven by {} at {:g} V ({})", pin->name, *in, supplies.name(input), cells.netlist.pin_name(from), *driven, supplies.name(driver)));
                    if (in && high)
                    {
                        using Type = le::LibertyLevelShifterType;
                        if ((cell->level_shifter_type == Type::LH && *in > *high + same_volts) || (cell->level_shifter_type == Type::HL && *in < *high - same_volts))
                            add(std::format("made for {}, but goes from {:g} to {:g} V", cell->level_shifter_type == Type::LH ? "low to high" : "high to low", *in, *high));
                    }
                    if (const le::LibertyCellData *d = timed[leaf] ? root.get_liberty_cell(timed[leaf]->id) : nullptr)
                    {
                        const auto within = [&](const std::optional<double> &at, const std::vector<double> &range, const char *side)
                        {
                            if (at && range.size() == 2 && (*at < range[0] - same_volts || *at > range[1] + same_volts))
                                add(std::format("its {} is at {:g} V, outside {:g} to {:g} V", side, *at, range[0], range[1]));
                        };
                        within(in, d->input_voltage_range, "input");
                        within(high, d->output_voltage_range, "output");
                    }
                    if (!why.empty())
                    {
                        out.try_emplace(leaf, std::move(why));
                        return;
                    }
                }
            });
        return listed(std::move(out));
    }

    std::vector<SupplyProblem> missing_isolation(const graph::TimingGraph &graph, const Supplies &supplies, std::span<const std::shared_ptr<const PowerState>> states)
    {
        using Status = SupplyState::Status;
        if (std::ranges::none_of(states, [](const auto &state) { return state->any_off(); }))
            return {};
        const Cells cells(graph, supplies);
        // The state in which `driver` is off and `load` on: null for none. There are few pairs.
        std::map<std::array<Index, 4>, const PowerState *> known;
        const auto exposed = [&](const Rails &driver, const Rails &load) -> const PowerState *
        {
            if (driver == load || driver.power == none || load.power == none)
                return nullptr;
            const auto [at, added] = known.try_emplace({driver.power, driver.ground, load.power, load.ground}, nullptr);
            if (!added)
                return at->second;
            const PowerState *both = nullptr, *one = nullptr;
            bool any_both = false;
            for (const auto &state : states)
            {
                const bool source_off = state->off(driver), sink_off = state->off(load);
                const bool source_known = source_off || state->of(driver.power).status == Status::on, sink_known = sink_off || state->of(load.power).status == Status::on;
                if (source_known && sink_known)
                {
                    any_both = true;
                    if (source_off && !sink_off && !both)
                        both = state.get();
                }
                else if (source_off && !one)
                    one = state.get();
            }
            return at->second = any_both ? both : one;
        };
        // What drives the data pin of each level shifter without an enable: its output is no
        // better than that.
        std::unordered_map<Index, Index> through;
        cells.each_net_edge(
            [&](const graph::Edge &edge)
            {
                if (const Index to = cells.pin(edge.to); cells.shifts(to) && !cells.isolates(to))
                    through.try_emplace(cells.netlist.pins()[to].instance, cells.pin(edge.from));
            });
        std::map<Index, std::string> out;
        cells.each_net_edge(
            [&](const graph::Edge &edge)
            {
                const Index to = cells.pin(edge.to);
                const Rails load = supplies.rails(to);
                if (load.power == none || cells.shifts(to) || cells.isolates(to))
                    return;
                Index from = cells.pin(edge.from);
                for (std::size_t hops = 0; hops <= through.size(); ++hops)
                {
                    const Rails driver = supplies.rails(from);
                    if (const PowerState *state = exposed(driver, load))
                    {
                        const Index off = state->off(driver.power) ? driver.power : driver.ground;
                        out.try_emplace(to, std::format("on ({}) in {}, where {} is off ({})", supplies.name(load.power), state->name(), cells.netlist.pin_name(from), supplies.name(off)));
                        return;
                    }
                    const Index leaf = cells.netlist.pins()[from].instance;
                    const auto next = leaf == none ? through.end() : through.find(leaf);
                    if (next == through.end())
                        return;
                    from = next->second;
                }
            });
        return listed(std::move(out));
    }

    std::vector<SupplyProblem> switched_always_on(const Supplies &supplies)
    {
        using Type = le::LibertyPgType;
        if (supplies.switches().empty())
            return {};
        std::vector<SupplyProblem> out;
        const auto &leaves = supplies.cells()->leaves;
        for (Index i = 0; i < leaves.size(); ++i)
        {
            const CompiledCell *cell = leaves[i].cell;
            if (!cell || cell->is_isolation_cell || cell->is_clock_isolation_cell)
                continue;
            // The pins that have to stay on: backup ones, else those of the always-on outputs.
            std::vector<std::size_t> pins;
            for (std::size_t pg = 0; pg < cell->pg_pins.size(); ++pg)
                if (cell->pg_pins[pg].pg_type == Type::BACKUP_POWER || cell->pg_pins[pg].pg_type == Type::BACKUP_GROUND)
                    pins.push_back(pg);
            if (pins.empty())
                for (const CompiledPin &pin : cell->pins)
                    if (pin.always_on || (cell->always_on && pin.direction == le::LibertyPinDirection::OUTPUT))
                        for (const int pg : {pin.power_pin, pin.ground_pin})
                            if (pg >= 0)
                                pins.push_back(static_cast<std::size_t>(pg));
            for (const std::size_t pg : pins)
                if (const Index s = supplies.pg_supply(i, pg); s != none && !supplies.supplies()[s].switches.empty())
                {
                    out.push_back({i, std::format("{} is on {}, which a power switch feeds", cell->pg_pins[pg].name, supplies.name(s))});
                    break;
                }
        }
        return out;
    }

    std::vector<SupplyProblem> mismatched_supplies(const Supplies &supplies)
    {
        std::vector<SupplyProblem> out;
        for (const Disagreement &d : supplies.disagreements())
        {
            const std::string &pin = supplies.cells()->leaves[d.instance].cell->pg_pins[d.pg_pin].name;
            out.push_back({d.instance, d.by_domain ? std::format("{} has {} from the netlist; the primary supply of its domain {} is {}", pin, supplies.name(d.wired),
                                                                 supplies.domains()[supplies.domain(d.instance)].name, supplies.name(d.said))
                                                   : std::format("{} has {} from the power intent; the netlist connects {}", pin, supplies.name(d.said), supplies.name(d.wired))});
        }
        return out;
    }
}
