#include "report/pulses.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/table.hpp"
#include "search/pulses.hpp"

#include <algorithm>
#include <format>
#include <limits>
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
        constexpr std::array<const char *, search::pulse_kinds> kind_names{"high", "low", "period", "skew"};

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
        auto kinds = chosen(*parsed, "-kinds", kind_names);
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

        std::vector<Scenario> scenarios;
        std::vector<std::string> names;
        std::array<std::vector<WorstCheck<PulseCheck>>, search::pulse_kinds> worst;
        std::array<double, search::pulse_kinds> least;
        least.fill(std::numeric_limits<double>::infinity());
        std::vector<std::uint8_t> checked, unchecked;
        for (const le::StaScenarioId id : *ids)
        {
            const std::string &name = root.get_sta_scenario(id)->name;
            auto slacks = engine.slacks(view, id);
            if (!slacks)
                return fail(slacks.error().id, std::format("scenario {}: {}", name, slacks.error().text));
            const search::PulseChecks checks = search::check_pulses(root, **slacks, wanted, parsed->has("-with_passing"), &engine.executor(), &engine.messages());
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
            names.push_back(name);
            scenarios.push_back({name, std::move(*slacks)});
        }

        const le::StaModeData &mode = *root.get_sta_mode(root.get_sta_scenario(ids->front())->mode);
        util::UserUnits units;
        units.set_scale(Quantity::time, model::shown_unit(Quantity::time, mode, view.user_units()));
        const netlist::FlatNetlist &n = scenarios.front().network().graph().netlist();
        std::string out = header("sta_clock_pulses", args, n.top_name(), names, std::format("times in {}", units.name(Quantity::time)), date);
        out += "\n";

        const auto value = [&](double x) { return number(x / units.scale(Quantity::time), *decimals); };
        std::array<std::size_t, search::pulse_kinds> failing{};
        Table summary({{.title = "Fail", .number = true, .min_width = 6}, {.title = "Checked", .number = true}, {.title = "Worst slack", .number = true}, {.title = "Pulse"}});
        summary.section("Summary");
        for (std::size_t k = 0; k < search::pulse_kinds; ++k)
        {
            if (!(*kinds)[k])
                continue;
            const auto pins = std::ranges::count_if(checked, [&](std::uint8_t bits) { return (bits & search::pulse_bit(static_cast<PulseKind>(k))) != 0; });
            failing[k] = static_cast<std::size_t>(std::ranges::count_if(worst[k], [](const auto &r) { return r.check.slack() < 0; }));
            summary.row({std::to_string(failing[k]), std::to_string(pins), pins ? value(least[k]) : "-", kind_names[k]});
        }
        out += summary.text();
        if (const auto skipped = std::ranges::count(unchecked, std::uint8_t{1}))
            out += std::format("Not checked: {} pin{} with a minimum or a largest skew, where no clock gets or its pulse isn't known{}.\n\n", skipped, skipped == 1 ? "" : "s", scenarios.size() > 1 ? " in some scenario" : "");

        for (std::size_t k = 0; k < search::pulse_kinds; ++k)
        {
            std::vector<WorstCheck<PulseCheck>> &rows = worst[k];
            if (rows.empty() || !*most)
                continue;
            const bool width = static_cast<PulseKind>(k) != PulseKind::period, skew = static_cast<PulseKind>(k) == PulseKind::skew;
            const std::size_t shown = std::min(rows.size(), *most), all = rows.size();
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
            table.section(std::format("{}: {} fail{}", kind_names[k], failing[k], failing[k] == 1 ? "s" : ""));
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
            out += table.text();
            if (shown < all)
                out += std::format("{} more; -count shows more of them\n\n", all - shown);
        }
        return out;
    }
}
