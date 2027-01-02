#include "spice/bench.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace sta::spice
{
    using delaycalc::rise;
    using delaycalc::Thresholds;
    using le::liberty::CompiledCell;
    using le::liberty::CompiledLibrary;

    Supplies::Supplies(const le::Root &root, const Setup &setup, le::StaCornerId corner) : corner_(root.get_sta_corner(corner))
    {
        if (!corner_)
        {
            given_ = setup.voltages;
            nominal_ = setup.voltage;
            return;
        }
        nominal_ = corner_->voltage;
        for (const auto &id : root.get_sta_corner_supply_voltages(corner))
            if (const auto *d = root.get_sta_supply_voltage(id))
                given_[d->name] = d->voltage;
    }

    Result<Rail> Supplies::of(const Netlisted &c, int pg_pin) const
    {
        if (const auto at = static_cast<std::size_t>(pg_pin); at < c.rails.size() && c.rails[at])
            return *c.rails[at];
        const auto &pg = c.cell->pg_pins[pg_pin];
        const std::string &net = pg.voltage_name.empty() ? pg.name : pg.voltage_name;
        for (const std::string &name : {net, pg.name})
            if (const auto found = given_.find(name); found != given_.end())
                return Rail{name, found->second};
        if (const auto volts = scaled(pg.voltage, *c.library))
            return Rail{net, *volts};
        return unknown(*c.cell, net);
    }

    Result<Rail> Supplies::of(const CompiledCell &cell, const CompiledLibrary &library, const std::string &net) const
    {
        if (const auto found = given_.find(net); found != given_.end())
            return Rail{net, found->second};
        if (const auto volts = scaled(library.voltage(net), library))
            return Rail{net, *volts};
        return unknown(cell, net);
    }

    Result<Swing> Supplies::swing(const Netlisted &c, int pin) const
    {
        const CompiledCell &cell = *c.cell;
        Swing out;
        for (const bool power : {false, true})
        {
            int rail = power ? cell.pins[pin].power_pin : cell.pins[pin].ground_pin;
            for (int i = 0; rail < 0 && i < static_cast<int>(cell.pg_pins.size()); ++i)
                if (cell.pg_pins[i].pg_type == (power ? le::LibertyPgType::PRIMARY_POWER : le::LibertyPgType::PRIMARY_GROUND))
                    rail = i;
            Rail &side = power ? out.high : out.low;
            if (rail >= 0)
            {
                auto found = of(c, rail);
                if (!found)
                    return std::unexpected(found.error());
                side = std::move(*found);
                continue;
            }
            // No pg_pins: the highest and the lowest of its supplies.
            std::optional<Rail> best;
            for (const CellPort &port : c.ports)
                if (port.kind == CellPort::Kind::supply)
                {
                    auto found = of(cell, *c.library, port.supply);
                    if (!found)
                        return std::unexpected(found.error());
                    if (!best || (power ? found->volts > best->volts : found->volts < best->volts))
                        best = std::move(*found);
                }
            if (!best)
                return unknown(cell, power ? "its power" : "its ground");
            side = std::move(*best);
        }
        return out;
    }

    std::optional<double> Supplies::scaled(std::optional<double> volts, const CompiledLibrary &library) const
    {
        if (volts && nominal_ && *volts == library.data().nom_voltage)
            return nominal_;
        return volts;
    }

    std::unexpected<Error> Supplies::unknown(const CompiledCell &cell, const std::string &net) const
    {
        return fail("STA-SPC-013", std::format("cell {}: {}the library {} no voltage for {}", cell.name, corner_ ? std::format("corner {} and ", corner_->name) : "",
                                                corner_ ? "have" : "has", net));
    }

    Result<Netlisted> Bench::find(const CompiledCell &cell, const CompiledLibrary &library) const
    {
        Netlisted out{.cell = &cell, .library = &library, .subckt = netlists_.find(cell.name), .ports = {}};
        if (!out.subckt)
            return fail("STA-SPC-012", std::format("cell {} has no .subckt in the setup's cell_netlists", cell.name));
        auto ports = match_ports(cell, *out.subckt, setup_);
        if (!ports)
            return std::unexpected(ports.error());
        out.ports = std::move(*ports);
        return out;
    }

    Result<void> Bench::place(const Netlisted &c, const std::string &name, std::vector<std::string> nodes, std::span<const Bit> levels)
    {
        std::vector<std::string> ports;
        for (const CellPort &port : c.ports)
        {
            if (port.kind == CellPort::Kind::pin)
            {
                std::string &node = nodes[port.index];
                if (node.empty() && levels[port.index])
                {
                    const auto levels_of = swing(c, port.index);
                    if (!levels_of)
                        return std::unexpected(levels_of.error());
                    node = rail(levels_of->rail(*levels[port.index]));
                }
                else if (node.empty())
                    node = circuit.name(name + "_" + c.cell->pins[port.index].name);
                ports.push_back(node);
                continue;
            }
            const auto supply = port.kind == CellPort::Kind::pg_pin ? supplies_.of(c, port.index) : supplies_.of(*c.cell, *c.library, port.supply);
            if (!supply)
                return std::unexpected(supply.error());
            ports.push_back(rail(*supply));
        }
        circuit.cell(name, *c.subckt, ports);
        return {};
    }

    Shape ramp(double slew) { return {{0, 0}, {1, slew}}; }

    double when(const Shape &shape, double fraction)
    {
        for (std::size_t i = 1; i < shape.size(); ++i)
            if (const auto &[a, at_a] = shape[i - 1]; fraction <= shape[i].first)
                return at_a + (fraction - a) / (shape[i].first - a) * (shape[i].second - at_a);
        return shape.back().second;
    }

    double run_end(double wanted, double corner, double step) { return corner + (std::ceil((wanted - corner) / step) + 0.237) * step; }

    Shape driver_shape(const CompiledLibrary &library, const Thresholds &thresholds, const le::liberty::CompiledPin &pin, int rf, double slew)
    {
        const auto *table = library.driver_waveform(rf == rise ? pin.driver_waveform_rise : pin.driver_waveform_fall);
        if (!table || table->dimensions() != 2)
            return ramp(slew);
        const std::size_t across = table->variable(0) == le::LibertyTableVariable::NORMALIZED_VOLTAGE ? 0 : 1;
        const auto fractions = table->axis(across);
        const auto at = [&](double fraction)
        {
            le::liberty::TableArgs args;
            args.input_transition = thresholds.to_table(slew, rf);
            args.normalized_voltage = fraction;
            return table->lookup_clamped(args);
        };
        Shape out;
        for (const double fraction : fractions)
            if (fraction >= 0 && fraction <= 1)
                out.emplace_back(fraction, at(fraction));
        // One that stands still, or doesn't start and end at the supplies, can't be played.
        if (out.size() < 2 || out.front().first != 0 || out.back().first != 1 || std::ranges::adjacent_find(out, [](const auto &a, const auto &b) { return a.second >= b.second; }) != out.end())
            return ramp(slew);
        // A falling one's thresholds count from the top.
        const auto done = [&](double level) { return at(rf == rise ? level : 1 - level); };
        const double between = std::abs(done(thresholds.upper[rf]) - done(thresholds.lower[rf])), first = out.front().second;
        if (between <= 0)
            return ramp(slew);
        const double scale = slew * (thresholds.upper[rf] - thresholds.lower[rf]) / between;
        for (auto &[fraction, time] : out)
            time = (time - first) * scale;
        return out;
    }
}
