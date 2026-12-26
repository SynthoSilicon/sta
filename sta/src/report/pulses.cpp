#include "report/pulses.hpp"

#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/path_names.hpp"
#include "report/table.hpp"
#include "search/pulses.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <ranges>
#include <utility>
#include <vector>

namespace sta::report
{
    namespace
    {
        using search::PulseCheck;
        using search::PulseKind;
        using search::PulseSource;
        using util::Quantity;

        // By PulseKind.
        constexpr std::array<const char *, search::pulse_kinds> short_names{"high", "low", "period", "skew"};
        constexpr std::array<const char *, search::pulse_kinds> pulse_names = []
        {
            std::array<const char *, search::pulse_kinds> out{};
            std::ranges::copy(report::kind_names | std::views::drop(path_kinds), out.begin());
            return out;
        }();

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                for (const char *flag : {"-kinds", "-scenarios"})
                    s.flags.push_back({.name = flag, .type = T::list});
                for (const char *flag : {"-count", "-digits"})
                    s.flags.push_back({.name = flag, .type = T::integer});
                s.flags.push_back({.name = "-with_passing", .type = T::flag});
                return s;
            }();
            return out;
        }

        struct Scenario
        {
            std::string name;
            std::shared_ptr<const search::Slacks> slacks;

            const search::ClockNetwork &network() const { return slacks->arrivals().clocks().network(); }
        };

        std::string source(const PulseCheck &c, const Scenario &scenario)
        {
            const netlist::FlatNetlist &n = scenario.network().graph().netlist();
            switch (c.source)
            {
            case PulseSource::library:
                return "library";
            case PulseSource::design:
                return "design";
            case PulseSource::clock:
                return "clock";
            case PulseSource::cell:
                return "cell " + n.instances()[c.on].name;
            case PulseSource::pin:
                break;
            }
            return "pin";
        }
    }

    Result<std::string> pulses(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_clock_pulses", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        auto kinds = chosen(*parsed, "-kinds", short_names);
        if (!kinds)
            return std::unexpected(kinds.error());
        if (!parsed->has("-kinds"))
            kinds->fill(true);
        const auto most = count(*parsed, "-count", 10, 0);
        if (!most)
            return std::unexpected(most.error());
        const auto decimals = digits(*parsed, model::options(root));
        if (!decimals)
            return std::unexpected(decimals.error());
        const auto ids = report::scenarios(root, *parsed);
        if (!ids)
            return std::unexpected(ids.error());

        std::uint8_t wanted = 0;
        for (std::size_t k = 0; k < kinds->size(); ++k)
            wanted |= (*kinds)[k] ? search::pulse_bit(static_cast<PulseKind>(k)) : 0;

        const util::UserUnits units = shown_units(view, *ids, {Quantity::time});
        const auto found = list_pulses(engine, view, {.scenarios = *ids, .units = units, .digits = *decimals, .most = *most, .passing = parsed->has("-with_passing")}, wanted);
        if (!found)
            return std::unexpected(found.error());
        Table summary({{.title = "Fail", .number = true, .min_width = 6}, {.title = "Checked", .number = true}, {.title = "Worst slack", .number = true}, {.title = "Pulse"}});
        summary.section("Summary");
        for (const KindSummary &k : found->kinds)
            summary.row({std::to_string(k.failing), std::to_string(k.checked), k.worst, k.name});
        return header("sta_clock_pulses", args, engine.linked_netlist()->top_name(), found->scenarios, std::format("times in {}", units.name(Quantity::time)), date) + "\n" +
               summary.text() + found->notes + found->tables;
    }

    Result<CheckLists> list_pulses(Engine &engine, const le::ext::ReadView &view, const CheckOptions &options, std::uint8_t kinds)
    {
        const le::Root &root = view.root();
        CheckLists out;
        std::vector<Scenario> scenarios;
        std::array<std::vector<WorstCheck<PulseCheck>>, search::pulse_kinds> worst;
        std::array<double, search::pulse_kinds> least;
        least.fill(std::numeric_limits<double>::infinity());
        std::vector<std::uint8_t> checked, unchecked;
        for (const le::StaScenarioId id : options.scenarios)
        {
            const std::string &name = root.get_sta_scenario(id)->name;
            auto slacks = engine.slacks(view, id);
            if (!slacks)
                return fail(slacks.error().id, std::format("scenario {}: {}", name, slacks.error().text));
            const search::PulseChecks checks = search::check_pulses(root, **slacks, kinds, options.passing, &engine.executor(), &engine.messages());
            checked.resize(checks.checked.size(), 0);
            unchecked.resize(checks.unchecked.size(), 0);
            for (std::size_t pin = 0; pin < checked.size(); ++pin)
            {
                checked[pin] |= checks.checked[pin];
                unchecked[pin] |= checks.unchecked[pin];
            }
            for (std::size_t k = 0; k < search::pulse_kinds; ++k)
            {
                least[k] = std::min(least[k], checks.worst[k]);
                keep_worst(worst[k], scenarios.size(), checks.checks, static_cast<PulseKind>(k));
            }
            out.scenarios.push_back(name);
            scenarios.push_back({name, std::move(*slacks)});
        }

        const util::UserUnits &units = options.units;
        const netlist::FlatNetlist &n = scenarios.front().network().graph().netlist();
        const auto value = [&](double x) { return number(x / units.scale(Quantity::time), options.digits); };
        const auto &shown_names = options.full_names ? pulse_names : short_names;
        std::array<std::size_t, search::pulse_kinds> failing{};
        for (std::size_t k = 0; k < search::pulse_kinds; ++k)
        {
            const std::uint8_t bit = search::pulse_bit(static_cast<PulseKind>(k));
            if (!(kinds & bit))
                continue;
            const auto pins = static_cast<std::size_t>(std::ranges::count_if(checked, [&](std::uint8_t bits) { return (bits & bit) != 0; }));
            failing[k] = static_cast<std::size_t>(std::ranges::count_if(worst[k], [](const auto &r) { return r.check.slack() < 0; }));
            out.kinds.push_back({.name = shown_names[k], .failing = failing[k], .checked = pins, .worst = pins ? value(least[k]) : "-", .unit = units.name(Quantity::time)});
        }
        if (const auto skipped = std::ranges::count(unchecked, std::uint8_t{1}))
            out.notes = std::format("Not checked: {} pin{} with a minimum or a largest skew, where no clock gets or its pulse isn't known{}.\n\n", skipped, skipped == 1 ? "" : "s", scenarios.size() > 1 ? " in some scenario" : "");

        for (std::size_t k = 0; k < search::pulse_kinds; ++k)
        {
            std::vector<WorstCheck<PulseCheck>> &rows = worst[k];
            if (rows.empty() || !options.most)
                continue;
            const bool width = static_cast<PulseKind>(k) != PulseKind::period, skew = static_cast<PulseKind>(k) == PulseKind::skew;
            const std::size_t shown = std::min(rows.size(), options.most), all = rows.size();
            std::ranges::partial_sort(rows, rows.begin() + static_cast<std::ptrdiff_t>(shown),
                                      [](const auto &a, const auto &b) { return std::pair(a.check.slack(), a.check.pin) < std::pair(b.check.slack(), b.check.pin); });
            std::vector<Column> columns;
            const auto numbers = [&](std::initializer_list<const char *> titles)
            {
                for (const char *title : titles)
                    columns.push_back({.title = title, .number = true, .min_width = 6});
            };
            numbers({"Slack", "Actual", skew ? "Maximum" : "Minimum", "Ideal"});
            if (width)
                numbers({"Starts", "Ends", "Credit"});
            const bool varied = width && std::ranges::any_of(scenarios, [](const Scenario &s) { return s.slacks->arrivals().clocks().sigmas() != 0; });
            if (varied)
                numbers({"Variation"});
            numbers({"Jitter"});
            columns.push_back({.title = skew ? "From pin" : "Minimum from"});
            columns.push_back({.title = "Clock"});
            if (scenarios.size() > 1)
                columns.push_back({.title = "Scenario"});
            columns.push_back({.title = "Pin"});
            Table table(std::move(columns));
            table.section(std::format("{}: {} fail{}", shown_names[k], failing[k], failing[k] == 1 ? "s" : ""));
            for (const auto &[scenario, c] : std::span(rows).first(shown))
            {
                std::vector<std::string> cells{value(c.slack()), value(c.actual()), value(c.limit), value(c.ideal)};
                if (width)
                    for (const double x : {c.opens, c.closes, c.credit})
                        cells.push_back(value(x));
                if (varied)
                    cells.push_back(value(c.variation));
                cells.push_back(value(c.jitter));
                cells.push_back(skew ? n.pin_name(c.from) : source(c, scenarios[scenario]));
                cells.push_back(scenarios[scenario].network().clocks()[static_cast<std::size_t>(c.clock)].name);
                if (scenarios.size() > 1)
                    cells.push_back(scenarios[scenario].name);
                cells.push_back(n.pin_name(c.pin));
                table.row(std::move(cells));
            }
            out.tables += table.text();
            if (shown < all)
                out.tables += std::format("{} more; -count shows more of them\n\n", all - shown);
        }
        return out;
    }
}
