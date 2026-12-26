#include "report/summary.hpp"

#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/glitches.hpp"
#include "report/limits.hpp"
#include "report/pulses.hpp"
#include "report/table.hpp"
#include "search/slacks.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <tuple>
#include <vector>

namespace sta::report
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::late;
        using search::SlackSummary;
        using util::Quantity;

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                s.flags.push_back({.name = "-scenarios", .type = T::list});
                s.flags.push_back({.name = "-digits", .type = T::integer});
                return s;
            }();
            return out;
        }

        // Setup's and hold's worst slack, their totals and how many endpoints fail.
        std::vector<Column> slack_columns(bool checked)
        {
            std::vector<Column> out;
            for (const char *side : {"Setup slack", "Hold slack"})
            {
                out.push_back({.title = side, .number = true});
                out.push_back({.title = "Total", .number = true, .min_width = 6});
                out.push_back({.title = "Fail", .number = true});
                if (checked)
                    out.push_back({.title = "Checked", .number = true});
            }
            return out;
        }
    }

    Result<std::string> summary(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_summary", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const auto decimals = digits(*parsed, model::options(root));
        if (!decimals)
            return std::unexpected(decimals.error());
        const auto ids = report::scenarios(root, *parsed);
        if (!ids)
            return std::unexpected(ids.error());
        const util::UserUnits units = shown_units(view, *ids, {Quantity::time, Quantity::capacitance});
        const std::vector<le::StaScenarioId> noisy = glitch_scenarios(root, *ids);

        const auto value = [&](double x) { return number(x / units.scale(Quantity::time), *decimals); };
        // Nothing is checked where the scenario is off for it.
        const auto slack_cells = [&](std::vector<std::string> &cells, const SlackSummary &s, bool checked)
        {
            const bool any = s.endpoints != 0;
            for (const std::string &text : {any ? value(s.worst) : "-", any ? value(s.total_negative) : "-", any ? std::to_string(s.violations) : "-"})
                cells.push_back(text);
            if (checked)
                cells.push_back(std::to_string(s.endpoints));
        };

        std::vector<Column> columns = slack_columns(false);
        for (const char *title : {"Pulses", "Limits", "Glitches"})
            columns.push_back({.title = title, .number = true});
        columns.push_back({.title = "Scenario"});
        Table all(std::move(columns));
        all.section("Scenarios");
        Table groups([]
                     {
                         std::vector<Column> out = slack_columns(true);
                         out.push_back({.title = "Path group"});
                         return out;
                     }());
        // Every scenario's, to take each endpoint's worst.
        std::vector<search::EndpointSlack> endpoints;
        std::vector<std::string> names;
        bool any_group = false;
        for (const le::StaScenarioId id : *ids)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(id);
            names.push_back(data.name);
            const auto slacks = engine.slacks(view, id);
            if (!slacks)
                return fail(slacks.error().id, std::format("scenario {}: {}", data.name, slacks.error().text));
            if (ids->size() > 1)
                endpoints.insert(endpoints.end(), (*slacks)->endpoints().begin(), (*slacks)->endpoints().end());

            std::vector<std::string> cells;
            for (const int mm : {late, early})
                slack_cells(cells, (*slacks)->summary(mm), false);
            const std::array one{id};
            const CheckOptions options{.scenarios = one, .units = units, .digits = *decimals, .most = 0};
            const auto pulses = list_pulses(engine, view, options, all_pulses);
            if (!pulses)
                return std::unexpected(pulses.error());
            const auto limits = list_limits(engine, view, options, all_limits);
            if (!limits)
                return std::unexpected(limits.error());
            CheckLists glitches;
            if (std::ranges::find(noisy, id) != noisy.end())
            {
                auto made = list_glitches(engine, view, options, all_glitches);
                if (!made)
                    return std::unexpected(made.error());
                glitches = std::move(*made);
            }
            for (const CheckLists *lists : std::initializer_list<const CheckLists *>{&*pulses, &*limits, &glitches})
                cells.push_back(std::ranges::any_of(lists->kinds, [](const KindSummary &k) { return k.checked != 0; }) ? std::to_string(lists->failing()) : "-");
            cells.push_back(data.name);
            all.row(std::move(cells));

            groups.section(ids->size() > 1 ? "Path groups in " + data.name : "Path groups");
            const std::array by_group{(*slacks)->summaries(early), (*slacks)->summaries(late)};
            for (int g = 0; g < (*slacks)->group_count(); ++g)
            {
                const SlackSummary &setup = by_group[late][static_cast<std::size_t>(g)], &hold = by_group[early][static_cast<std::size_t>(g)];
                if (!setup.endpoints && !hold.endpoints)
                    continue;
                std::vector<std::string> row;
                slack_cells(row, setup, true);
                slack_cells(row, hold, true);
                row.push_back((*slacks)->group_name(g));
                groups.row(std::move(row));
                any_group = true;
            }
        }
        if (ids->size() > 1)
        {
            std::ranges::sort(endpoints, {}, [](const search::EndpointSlack &e) { return std::tuple(e.endpoint, e.mm, e.slack); });
            std::array<SlackSummary, 2> sides;
            for (std::size_t i = 0; i < endpoints.size(); ++i)
                if (i == 0 || endpoints[i].endpoint != endpoints[i - 1].endpoint || endpoints[i].mm != endpoints[i - 1].mm)
                    sides[static_cast<std::size_t>(endpoints[i].mm)].add(endpoints[i].slack);
            std::vector<std::string> cells;
            for (const int mm : {late, early})
                slack_cells(cells, sides[static_cast<std::size_t>(mm)], false);
            cells.insert(cells.end(), {"", "", "", "(each endpoint's worst of all)"});
            all.row(std::move(cells));
        }
        return header("sta_summary", args, engine.linked_netlist()->top_name(), names, std::format("times in {}", units.name(Quantity::time)), date) + "\n" + all.text() + (any_group ? groups.text() : "No path is checked.\n\n");
    }
}
