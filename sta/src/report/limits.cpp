#include "report/limits.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/table.hpp"
#include "search/limits.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>
#include <vector>

namespace sta::report
{
    namespace
    {
        using namespace delaycalc;
        using netlist::Index;
        using search::LimitCheck;
        using search::LimitKind;
        using search::LimitSource;
        using util::Quantity;

        // By LimitKind: SDC's names for them.
        constexpr std::array<const char *, search::limit_kinds> kind_names{"max_transition", "max_capacitance", "min_capacitance", "max_fanout"};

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
        struct Reported
        {
            std::size_t scenario;
            LimitCheck check;
        };

        std::string source(const LimitCheck &c, const Scenario &scenario)
        {
            const netlist::FlatNetlist &n = scenario.network().graph().netlist();
            switch (c.source)
            {
            case LimitSource::library:
                return "library";
            case LimitSource::library_default:
                return "library default";
            case LimitSource::driving_cell:
                return "driving cell";
            case LimitSource::design:
                return "design";
            case LimitSource::clock:
                return "clock " + scenario.network().clocks()[c.on].name;
            case LimitSource::cell:
                return "cell " + n.instances()[c.on].name;
            case LimitSource::pin:
                break;
            }
            return (n.pins()[c.on].is_port() ? "port " : "pin ") + n.pin_name(c.on);
        }
    }

    Result<std::string> limits(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_limits", args);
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
            wanted |= (*kinds)[k] ? search::limit_bit(static_cast<LimitKind>(k)) : 0;

        std::vector<Scenario> scenarios;
        std::vector<std::string> names, off;
        // Each pin's worst of each kind over the scenarios: by kind, in pin order.
        std::array<std::vector<Reported>, search::limit_kinds> worst;
        std::array<double, search::limit_kinds> least;
        least.fill(std::numeric_limits<double>::infinity());
        std::vector<std::uint8_t> limited, ideal;
        for (const le::StaScenarioId id : *ids)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(id);
            const auto failed = [&](const Error &error) { return fail(error.id, std::format("scenario {}: {}", data.name, error.text)); };
            if (!data.drv)
            {
                off.push_back(data.name);
                continue;
            }
            auto slacks = engine.slacks(view, id);
            if (!slacks)
                return failed(slacks.error());
            const search::SlackInputs &in = (*slacks)->inputs();
            const auto libraries = model::corner_libraries(*root.get_sta_corner(data.corner), *in.libraries, true);
            if (!libraries)
                return failed(libraries.error());
            const std::size_t index = scenarios.size();
            const search::LimitChecks checks =
                search::check_limits(root,
                                     {.arrivals = (*slacks)->arrivals(), .binding = {in.binding[early], in.binding[late]}, .libraries = *libraries, .kinds = wanted, .passing = parsed->has("-with_passing")},
                                     &engine.executor(), &engine.messages());
            limited.resize(checks.limited.size(), 0);
            ideal.resize(checks.ideal.size(), 0);
            for (std::size_t pin = 0; pin < limited.size(); ++pin)
            {
                limited[pin] |= checks.limited[pin];
                ideal[pin] |= checks.ideal[pin];
            }
            for (std::size_t k = 0; k < search::limit_kinds; ++k)
            {
                least[k] = std::min(least[k], checks.worst[k]);
                std::vector<Reported> merged;
                auto old = worst[k].begin();
                for (const LimitCheck &c : checks.checks)
                {
                    if (static_cast<std::size_t>(c.kind) != k)
                        continue;
                    for (; old != worst[k].end() && old->check.pin < c.pin; ++old)
                        merged.push_back(*old);
                    const bool both = old != worst[k].end() && old->check.pin == c.pin;
                    merged.push_back(both && old->check.slack() <= c.slack() ? *old : Reported{index, c});
                    old += both;
                }
                merged.insert(merged.end(), old, worst[k].end());
                worst[k] = std::move(merged);
            }
            names.push_back(data.name);
            scenarios.push_back({data.name, std::move(*slacks)});
        }
        if (scenarios.empty())
            return fail("STA-RPT-007", std::format("limits aren't checked in {}: drv is off", joined(off)));

        const le::StaModeData &mode = *root.get_sta_mode(root.get_sta_scenario(ids->front())->mode);
        util::UserUnits units;
        for (const Quantity q : {Quantity::time, Quantity::capacitance})
            units.set_scale(q, model::shown_unit(q, mode, view.user_units()));
        const netlist::FlatNetlist &n = scenarios.front().network().graph().netlist();
        std::string out = header("sta_limits", args, n.top_name(), names, std::format("times in {}, loads in {}", units.name(Quantity::time), units.name(Quantity::capacitance)), date);
        if (!off.empty())
            out += std::format("Not checked (drv is off): {}\n", joined(off));
        out += "\n";

        const auto value = [&](LimitKind kind, double x)
        {
            if (kind != LimitKind::max_fanout)
                return number(x / units.scale(kind == LimitKind::max_transition ? Quantity::time : Quantity::capacitance), *decimals);
            // Mostly whole numbers.
            return number(x, x == std::round(x) ? 0 : *decimals);
        };
        std::array<std::size_t, search::limit_kinds> failing{};
        Table summary({{.title = "Fail", .number = true, .min_width = 6}, {.title = "Checked", .number = true}, {.title = "Worst slack", .number = true}, {.title = "Limit"}});
        summary.section("Summary");
        for (std::size_t k = 0; k < search::limit_kinds; ++k)
        {
            if (!(*kinds)[k])
                continue;
            const auto kind = static_cast<LimitKind>(k);
            const auto checked = std::ranges::count_if(limited, [&](std::uint8_t bits) { return (bits & search::limit_bit(kind)) != 0; });
            failing[k] = static_cast<std::size_t>(std::ranges::count_if(worst[k], [](const Reported &r) { return r.check.slack() < 0; }));
            summary.row({std::to_string(failing[k]), std::to_string(checked), checked ? value(kind, least[k]) : "-", kind_names[k]});
        }
        out += summary.text();
        if (const auto skipped = std::ranges::count(ideal, std::uint8_t{1}))
            out += std::format("Not checked: {} pin{} on ideal nets or the networks of ideal clocks{}.\n\n", skipped, skipped == 1 ? "" : "s", scenarios.size() > 1 ? " in some scenario" : "");

        for (std::size_t k = 0; k < search::limit_kinds; ++k)
        {
            std::vector<Reported> &rows = worst[k];
            if (rows.empty() || !*most)
                continue;
            const auto kind = static_cast<LimitKind>(k);
            const std::size_t shown = std::min(rows.size(), *most), all = rows.size();
            std::ranges::partial_sort(rows, rows.begin() + static_cast<std::ptrdiff_t>(shown),
                                      [](const Reported &a, const Reported &b) { return std::pair(a.check.slack(), a.check.pin) < std::pair(b.check.slack(), b.check.pin); });
            std::vector<Column> columns;
            for (const char *title : {"Slack", "Actual", "Limit"})
                columns.push_back({.title = title, .number = true, .min_width = 6});
            const bool edges = kind != LimitKind::max_fanout;
            if (edges)
                columns.push_back({.title = "Edge"});
            columns.push_back({.title = "Limit from", .min_width = 15});
            if (scenarios.size() > 1)
                columns.push_back({.title = "Scenario"});
            columns.push_back({.title = "Pin"});
            Table table(std::move(columns));
            table.section(std::format("{}: {} fail{}", kind_names[k], failing[k], failing[k] == 1 ? "s" : ""));
            for (const auto &[scenario, c] : std::span(rows).first(shown))
            {
                std::vector<std::string> cells{value(kind, c.slack()), value(kind, c.actual), value(kind, c.limit)};
                if (edges)
                    cells.push_back(c.rf == rise ? "rise" : "fall");
                cells.push_back(source(c, scenarios[scenario]));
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
