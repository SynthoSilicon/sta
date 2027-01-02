#include "report/supplies.hpp"

#include "delaycalc/interpolated_cell.hpp"
#include "report/common.hpp"
#include "report/request.hpp"
#include "report/table.hpp"
#include "upf/voltage_exceptions.hpp"
#include "util/match.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <tuple>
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

        // Which cells are timed between two libraries, and how far to the safe side; empty without any.
        std::string interpolated(const graph::CornerBinding &early, const graph::CornerBinding &late, const Request &r)
        {
            struct Row
            {
                le::StaVoltageMethod method{};
                std::size_t cells = 0, checked = 0;
                std::optional<double> margin[2];
            };
            std::map<std::tuple<std::string, std::string, double>, Row> rows;
            const graph::CornerBinding *const bindings[2] = {&early, &late};
            for (std::size_t i = 0; i < early.cells.size(); ++i)
            {
                Row *counted = nullptr;
                for (const int mm : {delaycalc::early, delaycalc::late})
                {
                    const graph::CornerBinding &binding = *bindings[mm];
                    const delaycalc::InterpolatedCell *made = binding.interpolated ? binding.interpolated->find(binding.cells[i]) : nullptr;
                    if (!made)
                        continue;
                    const delaycalc::VoltagePlace &place = made->place();
                    Row &row = rows[{place.below->name(), place.above->name(), place.volts}];
                    row.method = place.method;
                    row.margin[mm] = std::abs(place.margin);
                    if (counted == &row)
                        continue;
                    counted = &row;
                    ++row.cells;
                    row.checked += std::ranges::any_of(made->cell().arcs, [](const le::liberty::CompiledArc &arc) { return graph::is_check(arc.timing_type); });
                }
            }
            if (rows.empty())
                return {};
            Table table({{"Voltage", true}, {"Library below"}, {"Library above"}, {"Method"}, {"Early margin", true}, {"Late margin", true}, {"Cells", true}});
            table.section("Cells interpolated between libraries");
            std::size_t checked = 0;
            for (const auto &[at, row] : rows)
            {
                const auto margin = [&](int mm) { return row.margin[mm] ? std::format("{:.1f} %", *row.margin[mm] * 100) : std::string("-"); };
                table.row({r.value(std::get<2>(at), util::Quantity::voltage), std::get<0>(at), std::get<1>(at), row.method == le::StaVoltageMethod::LOG ? "log" : "linear", margin(delaycalc::early),
                           margin(delaycalc::late), std::to_string(row.cells)});
                checked += row.checked;
            }
            std::string out = table.text();
            if (checked > 0)
                out += std::format("{} of them {} checks, such as setup and hold, whose times are interpolated without a margin.\n", checked, checked == 1 ? "has" : "have");
            return out;
        }

        // Which cells a voltage exception gives a library for other voltages; empty without any.
        std::string excepted(const power::Supplies &supplies, std::span<const power::SupplyVoltage> volts, const graph::CornerBinding &early, const graph::CornerBinding &late, const Request &r)
        {
            struct Row
            {
                std::set<Index> cells;
                bool analyses[2] = {};
            };
            // By library cell, power pin, supply, its voltage, the library's and the library.
            std::map<std::tuple<std::string, std::string, Index, double, double, std::string>, Row> rows;
            const graph::CornerBinding *const bindings[2] = {&early, &late};
            for (const int mm : {delaycalc::early, delaycalc::late})
                for (const power::OtherVoltage &one : power::other_voltages(supplies, volts, *bindings[mm], mm == delaycalc::late))
                {
                    Row &row = rows[{bindings[mm]->cells[one.leaf]->name, one.pin, one.supply, one.volts, one.library_volts, one.library->name()}];
                    row.cells.insert(one.leaf);
                    row.analyses[mm] = true;
                }
            if (rows.empty())
                return {};
            Table table({{"Library cell"}, {"Power pin"}, {"Supply"}, {"Voltage", true}, {"Library's", true}, {"Analysis"}, {"Cells", true}, {"Library"}, {"First cell"}});
            table.section("Cells with a library for another voltage, by voltage exceptions");
            for (const auto &[at, row] : rows)
            {
                const auto &[cell, pin, supply, have, theirs, library] = at;
                table.row({cell, pin, shown(supplies, supply), r.value(have, util::Quantity::voltage), r.value(theirs, util::Quantity::voltage),
                           row.analyses[0] && row.analyses[1] ? "both" : row.analyses[delaycalc::late] ? "late" : "early", std::to_string(row.cells.size()), library,
                           supplies.netlist()->instances()[*row.cells.begin()].name});
            }
            return table.text();
        }
    }

    std::string supplies(const le::Root &root, const power::Supplies &supplies)
    {
        std::vector<std::size_t> cells(supplies.domains().size()), pins(supplies.supplies().size());
        std::size_t no_domain = 0;
        for (Index i = 0; i < supplies.cells()->leaves.size(); ++i)
        {
            if (supplies.netlist()->instances()[i].deleted())
                continue;
            if (const Index domain = supplies.domain(i); domain != none)
                ++cells[domain];
            else
                ++no_domain;
            const le::liberty::CompiledCell *cell = supplies.cells()->leaves[i].cell;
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
            if (const le::liberty::CompiledCell *cell = supplies.cells()->leaves[i].cell)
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
            const auto early = engine.scenario_binding(view, r->scenarios[i], false), late = engine.scenario_binding(view, r->scenarios[i], true);
            if (early && late)
            {
                out += interpolated(**early, **late, *r);
                out += excepted(**supplies, volts, **early, **late, *r);
                const auto &a = (*early)->crossings, &b = (*late)->crossings;
                if (const std::size_t most = std::max(a ? a->size() : 0, b ? b->size() : 0); most > 0)
                    out += std::format("{} from a driver to a load {} between two voltages.\n", most == 1 ? std::string("1 connection") : std::format("{} connections", most), most == 1 ? "is" : "are");
            }
            else if (const Error &error = early ? late.error() : early.error(); error.id == "STA-UPF-021")
                out += std::format("It can't be timed: [{}] {}\n", error.id, error.text);
        }
        return r->header("sta_voltages", args, date, "voltages in " + r->units.name(util::Quantity::voltage)) + out;
    }
}
