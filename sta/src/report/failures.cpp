#include "report/failures.hpp"

#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/glitches.hpp"
#include "report/limits.hpp"
#include "report/path_names.hpp"
#include "report/pulses.hpp"
#include "report/table.hpp"
#include "search/paths.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace sta::report
{
    namespace
    {
        using graph::VertexId;
        using search::TimingPath;
        using util::Quantity;

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                s.flags.push_back({.name = "-scenarios", .type = T::list});
                for (const char *flag : {"-count", "-digits"})
                    s.flags.push_back({.name = flag, .type = T::integer});
                return s;
            }();
            return out;
        }

        // A failing path with where its scenario is among the report's.
        struct Failing
        {
            std::size_t scenario;
            std::shared_ptr<const search::Slacks> slacks; // that `names` reads
            std::shared_ptr<const LiveNames> names;
            TimingPath path;
        };

        struct PathLists : CheckLists
        {
            // Beside `kinds`: the sum of the negative slacks.
            std::vector<std::string> totals;
        };

        // Setup, hold and every other check at the end of a path.
        Result<PathLists> list_paths(Engine &engine, const le::ext::ReadView &view, const CheckOptions &options)
        {
            const le::Root &root = view.root();
            PathLists out;
            // Each endpoint's slack of each kind, in every scenario; and by kind the worst paths.
            std::vector<search::ClassSlack> slack;
            std::array<std::vector<Failing>, path_kinds> failing;
            const auto kind_of = [](const search::ClassSlack &s) { return (s.mm == delaycalc::late ? 0 : search::check_classes) + static_cast<std::size_t>(s.check); };
            for (const le::StaScenarioId id : options.scenarios)
            {
                const le::StaScenarioData &data = *root.get_sta_scenario(id);
                const auto slacks = engine.slacks(view, id);
                if (!slacks)
                    return fail(slacks.error().id, std::format("scenario {}: {}", data.name, slacks.error().text));
                const std::vector<search::ClassSlack> here = search::class_slacks(**slacks, &engine.executor(), &engine.messages());
                slack.insert(slack.end(), here.begin(), here.end());
                if (options.most)
                {
                    const auto names = std::make_shared<const LiveNames>(**slacks);
                    for (TimingPath &p : search::find_paths(**slacks, {.setup = data.setup, .hold = data.hold, .by_class = true, .max_paths = options.most, .slack_lesser_than = 0.0},
                                                            &engine.executor(), &engine.messages()))
                    {
                        const std::size_t kind = names->kind(p.check);
                        failing[kind].push_back({out.scenarios.size(), *slacks, names, std::move(p)});
                    }
                }
                out.scenarios.push_back(data.name);
            }

            // An endpoint counts once, with its worst.
            std::ranges::sort(slack, {}, [&](const search::ClassSlack &s) { return std::tuple(kind_of(s), s.endpoint, s.slack); });
            std::array<search::SlackSummary, path_kinds> summaries;
            for (std::size_t i = 0; i < slack.size(); ++i)
                if (const std::size_t kind = kind_of(slack[i]); i == 0 || kind != kind_of(slack[i - 1]) || slack[i].endpoint != slack[i - 1].endpoint)
                    summaries[kind].add(slack[i].slack);

            const auto value = [&](double x) { return number(x / options.units.scale(Quantity::time), options.digits); };
            for (std::size_t kind = 0; kind < path_kinds; ++kind)
            {
                const search::SlackSummary &all = summaries[kind];
                out.kinds.push_back({.name = kind_names[kind], .failing = all.violations, .checked = all.endpoints, .worst = all.endpoints ? value(all.worst) : "-",
                                     .unit = options.units.name(Quantity::time)});
                out.totals.push_back(all.endpoints ? value(all.total_negative) : "-");
                std::vector<Failing> &paths = failing[kind];
                if (paths.empty())
                    continue;

                std::ranges::stable_sort(paths, {}, [](const Failing &f) { return f.path.slack(); });
                std::vector<Column> columns{{.title = "Slack", .number = true, .min_width = 6}, {.title = "Group"}};
                if (out.scenarios.size() > 1)
                    columns.push_back({.title = "Scenario"});
                columns.push_back({.title = "Start"});
                columns.push_back({.title = "End"});
                Table table(std::move(columns));
                table.section(std::format("{}: {} fail{}", kind_names[kind], all.violations, all.violations == 1 ? "s" : ""));
                std::set<VertexId> shown;
                for (const Failing &f : paths)
                {
                    const search::Check &c = f.path.check;
                    if (shown.size() == options.most)
                        break;
                    if (!shown.insert(c.endpoint).second)
                        continue;
                    const search::PathPoint &start = f.path.points.front();
                    std::vector<std::string> cells{value(f.path.slack()), f.names->group(c.group)};
                    if (out.scenarios.size() > 1)
                        cells.push_back(out.scenarios[f.scenario]);
                    cells.push_back(f.names->name(start.vertex) + " " + edge_name(start.rf));
                    cells.push_back(f.names->name(c.endpoint) + " " + edge_name(c.rf));
                    table.row(std::move(cells));
                }
                out.tables += table.text();
                if (shown.size() < all.violations)
                    out.tables += std::format("{} more; -count shows more of them\n\n", all.violations - shown.size());
            }
            return out;
        }
    }

    Result<std::string> failures(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_failures", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const auto most = count(*parsed, "-count", 10, 0);
        if (!most)
            return std::unexpected(most.error());
        const auto decimals = digits(*parsed, model::options(root));
        if (!decimals)
            return std::unexpected(decimals.error());
        const auto ids = report::scenarios(root, *parsed);
        if (!ids)
            return std::unexpected(ids.error());
        const CheckOptions options{.scenarios = *ids, .units = shown_units(view, *ids, {Quantity::time, Quantity::capacitance}), .digits = *decimals, .most = *most, .full_names = true};

        const auto paths = list_paths(engine, view, options);
        if (!paths)
            return std::unexpected(paths.error());
        std::vector<CheckLists> all{*paths};
        auto pulses = list_pulses(engine, view, options, all_pulses);
        if (!pulses)
            return std::unexpected(pulses.error());
        all.push_back(std::move(*pulses));
        auto limits = list_limits(engine, view, options, all_limits);
        if (!limits)
            return std::unexpected(limits.error());
        all.push_back(std::move(*limits));
        std::string out = header("sta_failures", args, engine.linked_netlist()->top_name(), paths->scenarios,
                                 std::format("times in {}, loads in {}", options.units.name(Quantity::time), options.units.name(Quantity::capacitance)), date);
        if (!all.back().off.empty())
            out += std::format("Limits not checked (drv is off): {}\n", joined(all.back().off));
        if (const std::vector<le::StaScenarioId> noisy = glitch_scenarios(root, *ids); !noisy.empty())
        {
            CheckOptions of = options;
            of.scenarios = noisy;
            auto glitches = list_glitches(engine, view, of, all_glitches);
            if (!glitches)
                return std::unexpected(glitches.error());
            for (KindSummary &k : glitches->kinds)
                k.name += " glitch";
            if (!glitches->off.empty())
                out += std::format("Glitches not checked (no coupling capacitance): {}\n", joined(glitches->off));
            all.push_back(std::move(*glitches));
        }
        out += "\n";

        Table table({{.title = "Fail", .number = true, .min_width = 6},
                     {.title = "Checked", .number = true},
                     {.title = "Worst slack", .number = true},
                     {.title = "Total", .number = true, .min_width = 6},
                     {.title = "Unit"},
                     {.title = "Check"}});
        table.section("Summary");
        std::vector<std::string> unused;
        for (const CheckLists &lists : all)
            for (std::size_t k = 0; k < lists.kinds.size(); ++k)
            {
                const KindSummary &kind = lists.kinds[k];
                if (!kind.checked)
                    unused.push_back(kind.name);
                else
                    table.row({std::to_string(kind.failing), std::to_string(kind.checked), kind.worst, &lists == &all.front() ? paths->totals[k] : "", kind.unit, kind.name});
            }
        out += table.text();
        if (!unused.empty())
            out += std::format("Nothing to check: {}.\n\n", joined(unused));
        for (const CheckLists &lists : all)
            out += lists.notes;
        for (const CheckLists &lists : all)
            out += lists.tables;
        return out;
    }
}
