#include "report/supplies.hpp"

#include "report/common.hpp"
#include "report/request.hpp"
#include "report/table.hpp"
#include "util/match.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace sta::report
{
    using netlist::Index;
    using netlist::none;

    namespace
    {
        std::string shown(const power::Supplies &supplies, Index supply) { return supply == none ? "-" : std::string(supplies.name(supply)); }

        const char *shown(power::Origin origin)
        {
            switch (origin)
            {
            case power::Origin::pin: return "connect_supply_net -pins";
            case power::Origin::pg_type: return "connection by power pin type";
            case power::Origin::netlist: return "netlist";
            case power::Origin::strategy: return "strategy, switch or other supply";
            case power::Origin::domain: return "domain's primary supply";
            case power::Origin::unknown: break;
            }
            return "-";
        }
    }

    std::string supplies(const le::Root &root, const power::Supplies &supplies)
    {
        std::vector<std::size_t> cells(supplies.domains().size()), pins(supplies.supplies().size());
        std::size_t no_domain = 0;
        for (Index i = 0; i < supplies.cells()->leaves.size(); ++i)
        {
            if (const Index domain = supplies.domain(i); domain != none)
                ++cells[domain];
            else
                ++no_domain;
            const liberty::CompiledCell *cell = supplies.cells()->leaves[i].cell;
            for (std::size_t pg = 0; cell && pg < cell->pg_pins.size(); ++pg)
                if (const Index supply = supplies.pg_supply(i, pg); supply != none)
                    ++pins[supply];
        }
        std::string out;
        if (!supplies.domains().empty())
        {
            Table table({{"Power domain"}, {"Cells", true}, {"Power"}, {"Ground"}});
            table.section("Power domains and their primary supplies");
            for (std::size_t d = 0; d < cells.size(); ++d)
            {
                const power::Domain &domain = supplies.domains()[d];
                table.row({domain.name, std::to_string(cells[d]), shown(supplies, domain.primary.power), shown(supplies, domain.primary.ground)});
            }
            if (no_domain > 0)
                table.row({"(none)", std::to_string(no_domain), "-", "-"});
            out += table.text();
        }
        if (supplies.supplies().empty())
            return out + "No supplies: there is no power intent (read_upf), and the netlist connects no power pins.\n";
        Table table({{"Supply"}, {"Power pins", true}, {"Switched from"}, {"Other names"}});
        table.section("Supplies");
        for (std::size_t s = 0; s < pins.size(); ++s)
        {
            const power::Supply &supply = supplies.supplies()[s];
            std::vector<std::string> from, others;
            for (const Index i : supply.switches)
            {
                const power::Switch &one = supplies.switches()[i];
                for (const Index input : one.inputs)
                    from.push_back(std::format("{} by {}", shown(supplies, input), root.get_upf_power_switch(one.id)->name));
            }
            std::ranges::copy_if(supply.names, std::back_inserter(others), [&](const std::string &name) { return name != supply.name; });
            table.row({supply.name, std::to_string(pins[s]), joined(from), joined(others)});
        }
        return out + table.text();
    }

    std::string cell_supplies(const power::Supplies &supplies, std::span<const Index> leaves)
    {
        Table table({{"Power pin"}, {"Supply"}, {"Said by"}, {"Cell"}});
        table.section("Power pins");
        for (const Index i : leaves)
            if (const liberty::CompiledCell *cell = supplies.cells()->leaves[i].cell)
                for (std::size_t pg = 0; pg < cell->pg_pins.size(); ++pg)
                    table.row({std::format("{}/{}", supplies.netlist()->instances()[i].name, cell->pg_pins[pg].name), shown(supplies, supplies.pg_supply(i, pg)),
                               shown(supplies.pg_origin(i, pg)), cell->name});
        return table.text();
    }

    Result<std::string> supplies_command(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args)
    {
        static const sdc::ArgSpec spec{.flags = {{.name = "-cells", .type = sdc::ArgType::list}}, .positionals = {}, .exclusive = {}};
        const auto parsed = parse(spec, "sta_supplies", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const le::ext::ReadView view = ctx.read();
        const auto found = engine.supplies(view);
        if (!found)
            return std::unexpected(found.error());
        if (!parsed->has("-cells"))
            return supplies(view.root(), **found);
        std::vector<Index> leaves;
        std::vector<bool> listed((*found)->netlist()->instances().size());
        for (const std::string &word : parsed->list("-cells"))
        {
            const auto pattern = util::Pattern::make(word);
            if (!pattern)
                return std::unexpected(pattern.error());
            const std::vector<Index> matched = (*found)->netlist()->match_instances(*pattern);
            if (matched.empty())
                return fail("STA-RPT-001", std::format("-cells: no cell matches {}", word));
            for (const Index i : matched)
                if (!listed[i])
                {
                    listed[i] = true;
                    leaves.push_back(i);
                }
        }
        return cell_supplies(**found, leaves);
    }

    Result<std::string> voltages(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        static const sdc::ArgSpec spec = request_spec();
        const auto r = request(engine, view, spec, "sta_voltages", args);
        if (!r)
            return std::unexpected(r.error());
        const le::Root &root = view.root();
        const auto supplies = engine.supplies(view);
        if (!supplies)
            return std::unexpected(supplies.error());
        std::string out;
        for (std::size_t i = 0; i < r->scenarios.size(); ++i)
        {
            const le::StaScenarioData &scenario = *root.get_sta_scenario(r->scenarios[i]);
            const auto state = engine.power_state(view, scenario.mode);
            if (!state)
                return std::unexpected(state.error());
            const auto volts = power::voltages(root, **supplies, state->get(), scenario.mode, scenario.corner, &engine.messages());
            Table table({{"Supply"}, {"State"}, {"Early", true}, {"Late", true}, {"Said by"}});
            table.section("Supplies" + Request::in("scenario " + r->names[i], r->scenarios.size()) + (*state ? ", in power state " + (*state)->name() : ""));
            for (Index s = 0; s < volts.size(); ++s)
            {
                using Status = power::SupplyState::Status;
                using Origin = power::SupplyVoltage::Origin;
                const Status status = *state ? (*state)->of(s).status : Status::unknown;
                std::string by;
                switch (volts[s].origin)
                {
                case Origin::corner: by = "corner " + root.get_sta_corner(scenario.corner)->name; break;
                case Origin::sdc: by = "set_voltage"; break;
                case Origin::power_state: by = "power state"; break;
                case Origin::unknown: by = "-"; break;
                }
                if (volts[s].from != none)
                    by += std::format(", of {}", (*supplies)->name(volts[s].from));
                const auto shown_volts = [&](bool late) { return volts[s].volts[late] ? r->value(*volts[s].volts[late], util::Quantity::voltage) : std::string("-"); };
                table.row({std::string((*supplies)->name(s)), status == Status::on ? "on" : status == Status::off ? "off" : "-", shown_volts(false), shown_volts(true), std::move(by)});
            }
            out += volts.empty() ? "No supplies: there is no power intent (read_upf), and the netlist connects no power pins.\n" : table.text();
        }
        return r->header("sta_voltages", args, date, "voltages in " + r->units.name(util::Quantity::voltage)) + out;
    }
}
