#include "report/audit.hpp"

#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/table.hpp"
#include "search/audit.hpp"
#include "upf/voltages.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace sta::report
{
    namespace
    {
        using search::AuditKind;
        using search::Finding;
        constexpr std::size_t kinds = search::audit_kinds.size();

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                for (const char *flag : {"-only", "-skip", "-scenarios"})
                    s.flags.push_back({.name = flag, .type = T::list});
                s.flags.push_back({.name = "-count", .type = T::integer});
                s.exclusive = {{"-only", "-skip"}};
                return s;
            }();
            return out;
        }

        // One finding, and which scenarios have it.
        struct Reported
        {
            Finding finding;
            std::vector<std::size_t> scenarios;
        };

        // Adds one scenario's to those of the scenarios before.
        void merge(std::vector<Reported> &all, std::vector<Finding> found, std::size_t scenario)
        {
            std::ranges::sort(found);
            std::vector<Reported> out;
            out.reserve(std::max(all.size(), found.size()));
            auto old = all.begin();
            for (Finding &f : found)
            {
                for (; old != all.end() && old->finding < f; ++old)
                    out.push_back(std::move(*old));
                if (old != all.end() && old->finding == f)
                    out.push_back(std::move(*old++));
                else
                    out.push_back({std::move(f), {}});
                out.back().scenarios.push_back(scenario);
            }
            std::move(old, all.end(), std::back_inserter(out));
            all = std::move(out);
        }

        std::string name(const Finding &f, const netlist::FlatNetlist &n)
        {
            switch (f.object)
            {
            case Finding::Object::pin:
                return n.pin_name(f.index);
            case Finding::Object::net:
                return n.nets()[f.index].name;
            case Finding::Object::cell:
                return n.instances()[f.index].name;
            case Finding::Object::clock:
                break;
            }
            return f.clock;
        }
        const char *title(Finding::Object object)
        {
            switch (object)
            {
            case Finding::Object::pin:
                return "Pin";
            case Finding::Object::net:
                return "Net";
            case Finding::Object::cell:
                return "Cell";
            case Finding::Object::clock:
                break;
            }
            return "Clock";
        }
    }

    Result<std::string> audit(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_audit", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        std::array<const char *, kinds> kind_names;
        for (std::size_t k = 0; k < kinds; ++k)
            kind_names[k] = search::audit_kinds[k].name;
        const auto only = chosen(*parsed, "-only", kind_names), skip = chosen(*parsed, "-skip", kind_names);
        if (!only)
            return std::unexpected(only.error());
        if (!skip)
            return std::unexpected(skip.error());
        const auto most = count(*parsed, "-count", 10, 0);
        if (!most)
            return std::unexpected(most.error());
        const auto ids = report::scenarios(root, *parsed);
        if (!ids)
            return std::unexpected(ids.error());
        const auto wanted = [&](std::size_t k) { return parsed->has("-only") ? (*only)[k] : !(*skip)[k]; };

        const auto netlist = engine.netlist(view);
        if (!netlist)
            return std::unexpected(netlist.error());
        const auto supplies = engine.supplies(view);
        if (!supplies)
            return std::unexpected(supplies.error());
        const auto states = power::PowerState::all(root, *supplies);
        std::vector<std::string> names;
        std::array<std::vector<Reported>, kinds> found;
        // In how many scenarios a kind was looked for.
        std::array<std::size_t, kinds> looked{};
        std::string failures;
        for (const le::StaScenarioId id : *ids)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(id);
            const auto failed = [&](const Error &error) { return fail(error.id, std::format("scenario {}: {}", data.name, error.text)); };
            const std::size_t scenario = names.size();
            names.push_back(data.name);
            const auto network = engine.clock_network(view, data.mode);
            if (!network)
                return failed(network.error());
            if (!*network)
                return fail("STA-SCN-007", std::format("scenario {} has no mode", data.name));
            // What stops timing is often what is looked for here.
            const auto slacks = engine.slacks(view, id);
            const auto delays = engine.delay_calc(view, id);
            search::AuditInputs in{.network = **network,
                                   .delays = delays ? delays->get() : nullptr,
                                   .slacks = slacks ? slacks->get() : nullptr,
                                   .setup = data.setup,
                                   .hold = data.hold,
                                   .edge_limit = static_cast<int>(model::options(root).clock_lcm_limit)};
            const auto state = engine.power_state(view, data.mode);
            if (!state)
                return failed(state.error());
            in.supplies = *supplies;
            in.states = states;
            in.volts = power::voltages(root, **supplies, state->get(), data.mode, data.corner);
            in.shift = power::ShiftRule::of(root, data.mode);
            for (const bool late : {false, true})
            {
                auto binding = engine.scenario_binding(view, id, late);
                if (!binding) // `failures` says why the cells' voltages can't be used
                {
                    binding = engine.corner_binding(view, data.corner, late);
                    in.at_voltages = false;
                }
                if (!binding)
                    return failed(binding.error());
                in.binding[late] = *binding;
            }
            if (!slacks)
                failures += std::format("Scenario {} can't be timed: [{}] {}\n", data.name, slacks.error().id, slacks.error().text);
            for (std::size_t k = 0; k < kinds; ++k)
                if (const auto kind = static_cast<AuditKind>(k); wanted(k) && search::audit_possible(kind, in))
                {
                    merge(found[k], search::audit(kind, root, in), scenario);
                    ++looked[k];
                }
        }

        std::string out = header("sta_audit", args, (*netlist)->top_name(), names, "", date) + "\n";
        if (!failures.empty())
            out += failures + "\n";
        Table summary({{.title = "Found", .number = true, .min_width = 6}, {.title = "What", .min_width = 24}, {.title = ""}});
        summary.section("Summary");
        bool partly = false;
        for (std::size_t k = 0; k < kinds; ++k)
            if (wanted(k))
            {
                partly = partly || looked[k] < names.size();
                summary.row({looked[k] ? std::to_string(found[k].size()) : "-", kind_names[k], search::audit_kinds[k].finds});
            }
        out += summary.text();
        if (partly)
            for (std::size_t k = 0; k < kinds; ++k)
                if (wanted(k) && looked[k] < names.size())
                    out += std::format("{} wasn't looked for {}.\n", kind_names[k], looked[k] ? "in scenarios that can't be timed" : "without timing");
        if (partly)
            out += "\n";

        for (std::size_t k = 0; k < kinds; ++k)
        {
            if (found[k].empty() || !*most)
                continue;
            const std::span shown = std::span(found[k]).first(std::min(found[k].size(), *most));
            const bool reasons = std::ranges::any_of(shown, [](const Reported &r) { return !r.finding.why.empty(); });
            const bool scenarios = std::ranges::any_of(shown, [&](const Reported &r) { return r.scenarios.size() < names.size(); });
            std::vector<Column> columns;
            if (reasons)
                columns.push_back({.title = "Details", .min_width = 24});
            if (scenarios)
                columns.push_back({.title = "Scenarios"});
            columns.push_back({.title = title(shown.front().finding.object)});
            Table table(std::move(columns));
            table.section(std::format("{}: {}", kind_names[k], found[k].size()));
            for (const Reported &r : shown)
            {
                std::vector<std::string> cells;
                if (reasons)
                    cells.push_back(r.finding.why);
                if (scenarios)
                {
                    std::vector<std::string> in;
                    for (const std::size_t s : r.scenarios)
                        in.push_back(names[s]);
                    cells.push_back(in.size() == names.size() ? "all" : joined(in));
                }
                cells.push_back(name(r.finding, **netlist));
                table.row(std::move(cells));
            }
            out += table.text();
            if (shown.size() < found[k].size())
                out += std::format("{} more; -count shows more of them\n\n", found[k].size() - shown.size());
        }
        return out;
    }
}
