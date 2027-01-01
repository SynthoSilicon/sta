#include "report/glitches.hpp"

#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/table.hpp"
#include "si/glitches.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <tuple>
#include <vector>

namespace sta::report
{
    namespace
    {
        using namespace delaycalc;
        using netlist::Index;
        using si::Glitch;
        using si::GlitchLimit;
        using util::Quantity;

        // The level the net has and where the glitch goes from it, in the order of si::noise_regions.
        constexpr std::array<const char *, 4> type_names{"low_up", "high_down", "high_up", "low_down"};
        std::size_t type(const Glitch &g) { return static_cast<std::size_t>(std::ranges::find(si::noise_regions, g.region) - si::noise_regions.begin()); }

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                for (const char *flag : {"-types", "-scenarios"})
                    s.flags.push_back({.name = flag, .type = T::list});
                for (const char *flag : {"-count", "-digits"})
                    s.flags.push_back({.name = flag, .type = T::integer});
                for (const char *flag : {"-endpoints", "-with_passing", "-neighbours"})
                    s.flags.push_back({.name = flag, .type = T::flag});
                return s;
            }();
            return out;
        }

        struct Scenario
        {
            std::string name;
            std::shared_ptr<const si::Glitches> glitches;

            const DelayCalc &delays() const { return *glitches->arrivals().clocks().delays_ptr(); }
            // A glitch's receiver.
            Index receiver(const Glitch &g) const { return delays().graph().vertices()[delays().graph().edges()[g.edge].to].pin; }
        };
        struct Reported
        {
            Index pin;
            std::size_t type, scenario;
            const Glitch *glitch;
        };

        // Whether a register may store what gets to the glitch's receiver.
        bool at_endpoint(const Scenario &s, const Glitch &g)
        {
            const graph::TimingGraph &graph = s.delays().graph();
            if (!graph.checks_at(graph.edges()[g.edge].to).empty())
                return true;
            const le::liberty::CompiledPin *lib = s.delays().lib_pin(s.receiver(g), early);
            return lib && lib->is_clock;
        }

        const char *source(GlitchLimit from)
        {
            switch (from)
            {
            case GlitchLimit::table: return "library table";
            case GlitchLimit::curve: return "library curve";
            case GlitchLimit::option: break;
            }
            return "glitch_min_height";
        }

        const char *source(si::HoldingSource from) { return from == si::HoldingSource::transition ? "its transition times" : si::holding_source_name(from).data(); }
    }

    void warn_uncoupled(Engine &engine, const std::string &scenario, const si::CoupledNets &nets)
    {
        engine.messages().report("STA-SI-003", util::Severity::warning,
                                 std::format("scenario {}: no net of {} has a coupling capacitance to another net{}: no glitch is worked out", scenario, nets.nets,
                                             nets.estimated ? std::format(" ({} only an estimate's, to unknown neighbours)", nets.estimated) : ""));
    }

    Result<std::string> glitches(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_glitches", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        auto types = chosen(*parsed, "-types", type_names);
        if (!types)
            return std::unexpected(types.error());
        if (!parsed->has("-types"))
            types->fill(true);
        const auto most = count(*parsed, "-count", 10, 0);
        if (!most)
            return std::unexpected(most.error());
        const auto decimals = digits(*parsed, model::options(root));
        if (!decimals)
            return std::unexpected(decimals.error());
        const auto ids = report::scenarios(root, *parsed);
        if (!ids)
            return std::unexpected(ids.error());

        unsigned regions = 0;
        for (std::size_t t = 0; t < types->size(); ++t)
            regions |= (*types)[t] ? 1u << static_cast<int>(si::noise_regions[t]) : 0;

        const util::UserUnits units = shown_units(view, *ids, {Quantity::time, Quantity::capacitance});
        const auto found = list_glitches(engine, view, {.scenarios = *ids, .units = units, .digits = *decimals, .most = *most, .passing = parsed->has("-with_passing")}, regions,
                                         parsed->has("-endpoints"), parsed->has("-neighbours"));
        if (!found)
            return std::unexpected(found.error());
        if (found->scenarios.empty())
            return "";
        Table summary({{.title = "Fail", .number = true, .min_width = 6}, {.title = "Receivers", .number = true}, {.title = "Worst slack", .number = true}, {.title = "Glitch"}});
        summary.section("Summary: receivers with a glitch");
        for (const KindSummary &k : found->kinds)
            summary.row({std::to_string(k.failing), std::to_string(k.checked), k.worst, k.name});
        return header("sta_glitches", args, engine.linked_netlist()->top_name(), found->scenarios, std::format("heights in V, times in {}", units.name(Quantity::time)), date) +
               found->coupled + "\n" + summary.text() + found->notes + found->tables;
    }

    std::vector<le::StaScenarioId> glitch_scenarios(const le::Root &root, std::span<const le::StaScenarioId> scenarios)
    {
        std::vector<le::StaScenarioId> out;
        const bool all = model::options(root).glitches;
        for (const le::StaScenarioId id : scenarios)
            if (all || root.get_sta_scenario(id)->noise)
                out.push_back(id);
        return out;
    }

    Result<GlitchLists> list_glitches(Engine &engine, const le::ext::ReadView &view, const CheckOptions &options, unsigned regions, bool endpoints, bool neighbours)
    {
        const le::Root &root = view.root();
        GlitchLists out;
        std::vector<Scenario> scenarios;
        std::vector<Reported> all;
        std::vector<Index> unheld;
        std::vector<si::CoupledNets> coupled;
        for (const le::StaScenarioId id : options.scenarios)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(id);
            const auto nets = engine.coupled_nets(view, id);
            if (!nets)
                return fail(nets.error().id, std::format("scenario {}: {}", data.name, nets.error().text));
            if (!nets->coupled)
            {
                warn_uncoupled(engine, data.name, *nets);
                out.off.push_back(data.name);
                continue;
            }
            coupled.push_back(*nets);
            auto made = engine.glitches(view, id, regions);
            if (!made)
                return fail(made.error().id, std::format("scenario {}: {}", data.name, made.error().text));
            scenarios.push_back({data.name, std::move(*made)});
            out.scenarios.push_back(data.name);
            const Scenario &s = scenarios.back();
            for (const Glitch &g : s.glitches->all())
                if (!endpoints || at_endpoint(s, g))
                    all.push_back({s.receiver(g), type(g), scenarios.size() - 1, &g});
            unheld.insert(unheld.end(), s.glitches->unheld().begin(), s.glitches->unheld().end());
        }

        if (scenarios.empty())
            return out;

        const util::UserUnits &units = options.units;
        const netlist::FlatNetlist &n = scenarios.front().delays().graph().netlist();
        out.coupled = "Nets with coupling capacitances: ";
        const bool alike = std::ranges::all_of(coupled, [&](const si::CoupledNets &c) { return c == coupled.front(); });
        for (std::size_t i = 0; i < (alike ? 1 : coupled.size()); ++i)
        {
            const si::CoupledNets &c = coupled[i];
            out.coupled += std::format("{}{} of {}{}{}", i ? "; " : "", c.coupled, c.nets, alike ? "" : " in " + out.scenarios[i],
                               c.estimated ? std::format(" ({} more only an estimate's, not used)", c.estimated) : "");
        }
        out.coupled += "\n";
        const auto volts = [&](double x) { return std::isfinite(x) ? number(x, options.digits) : std::string("none"); };
        const auto time = [&](double x) { return number(x / units.scale(Quantity::time), options.digits); };

        // Each receiver's worst of each type, then of all.
        const auto key = [](const Reported &r) { return std::tuple(r.pin, r.type, !r.glitch->fails(), r.glitch->slack(), r.scenario, r.glitch->edge); };
        std::ranges::sort(all, {}, key);
        const auto repeated = std::ranges::unique(all, {}, [](const Reported &r) { return std::pair(r.pin, r.type); });
        all.erase(repeated.begin(), repeated.end());
        std::array<std::size_t, type_names.size()> failing{}, checked{}, dying{};
        std::array<double, type_names.size()> least;
        least.fill(std::numeric_limits<double>::infinity());
        for (const Reported &r : all)
        {
            ++checked[r.type];
            failing[r.type] += r.glitch->fails();
            if (r.glitch->dies_out)
                ++dying[r.type];
            else
                least[r.type] = std::min(least[r.type], r.glitch->slack());
        }
        for (std::size_t t = 0; t < type_names.size(); ++t)
            if (regions & (1u << static_cast<int>(si::noise_regions[t])))
                out.kinds.push_back({.name = type_names[t], .failing = failing[t], .checked = checked[t], .worst = checked[t] > dying[t] ? volts(least[t]) : "-", .unit = "V"});
        std::ranges::sort(unheld);
        const auto twice = std::ranges::unique(unheld);
        unheld.erase(twice.begin(), twice.end());
        if (!unheld.empty())
            out.notes = std::format("Not checked: {} net{}, such as {}, whose driver doesn't say how strongly it holds {}.\n\n", unheld.size(), unheld.size() == 1 ? "" : "s", n.nets()[unheld.front()].name,
                               unheld.size() == 1 ? "it" : "them");

        std::ranges::sort(all, {}, [](const Reported &r) { return std::tuple(r.pin, !r.glitch->fails(), r.glitch->slack(), r.type); });
        const auto lesser = std::ranges::unique(all, {}, &Reported::pin);
        all.erase(lesser.begin(), lesser.end());
        const auto fails = static_cast<std::size_t>(std::ranges::count_if(all, [](const Reported &r) { return r.glitch->fails(); }));
        const auto die = static_cast<std::size_t>(std::ranges::count_if(all, [](const Reported &r) { return r.glitch->dies_out; }));
        if (die)
            out.notes += std::format("{} more receiver{} a higher glitch than {} bear{}, which dies out in the gates behind (follow_glitches).\n\n", die, die == 1 ? " gets" : "s get", die == 1 ? "it" : "they", die == 1 ? "s" : "");
        if (!options.passing)
            std::erase_if(all, [](const Reported &r) { return !r.glitch->fails(); });
        const std::size_t shown = std::min(all.size(), options.most);
        if (!shown)
            return out;
        std::ranges::partial_sort(all, all.begin() + static_cast<std::ptrdiff_t>(shown), {},
                                  [](const Reported &r) { return std::tuple(!r.glitch->fails(), r.glitch->slack(), -r.glitch->height, r.pin); });

        std::vector<Column> columns;
        for (const char *title : {"Slack", "Height", "Limit", "Width"})
            columns.push_back({.title = title, .number = true, .min_width = 6});
        columns.push_back({.title = "Glitch"});
        columns.push_back({.title = "Limit from"});
        columns.push_back({.title = "Neighbours", .number = true});
        if (scenarios.size() > 1)
            columns.push_back({.title = "Scenario"});
        for (const char *title : {"Net", "Receiver", "Strongest neighbour"})
            columns.push_back({.title = title});
        // Only worth a column where some glitch got through a gate, or died in one.
        const bool followed = std::ranges::any_of(std::span(all).first(shown), [&](const Reported &r)
                                                  { return r.glitch->dies_out || (r.glitch->reaches != graph::none && r.glitch->reaches != scenarios[r.scenario].delays().graph().edges()[r.glitch->edge].to); });
        if (followed)
            columns.push_back({.title = "Reaches"});
        Table table(std::move(columns));
        table.section(std::format("Glitches: {} receiver{} fail{}", fails, fails == 1 ? "" : "s", fails == 1 ? "s" : ""));
        std::string behind;
        for (const Reported &r : std::span(all).first(shown))
        {
            const Scenario &s = scenarios[r.scenario];
            const Glitch &g = *r.glitch;
            auto detail = s.glitches->detail(g);
            if (!detail)
                return std::unexpected(detail.error());
            std::ranges::stable_sort(detail->neighbours, std::ranges::greater(), [](const auto &x) { return std::pair(x.adds, x.height); });
            const auto name = [&](Index net) { return n.nets()[net].name; };
            std::vector<std::string> cells{volts(g.slack()), volts(g.height), volts(g.limit), time(g.width), type_names[r.type], source(g.from), std::to_string(detail->neighbours.size())};
            if (scenarios.size() > 1)
                cells.push_back(s.name);
            cells.insert(cells.end(), {n.nets()[n.pins()[r.pin].net].name, n.pin_name(r.pin), detail->neighbours.empty() ? "" : name(detail->neighbours.front().net)});
            if (followed)
                cells.push_back(g.dies_out ? "dies out" : g.reaches == graph::none ? "" : n.pin_name(s.delays().graph().vertices()[g.reaches].pin));
            table.row(std::move(cells));
            if (!neighbours)
                continue;
            Table each({{.title = "Adds", .number = true, .min_width = 6},
                        {.title = "Alone", .number = true, .min_width = 6},
                        {.title = "Coupling", .number = true},
                        {.title = "Transition", .number = true},
                        {.title = "Neighbour"}});
            each.section(std::format("{} at {}{}: held through {} ohm, from {}", type_names[r.type], n.pin_name(r.pin), scenarios.size() > 1 ? " in " + s.name : "", number(detail->holding.ohms, 0),
                                     source(detail->holding.source)));
            const int rf = g.region == si::NoiseRegion::above_low || g.region == si::NoiseRegion::above_high ? rise : fall;
            for (const auto &one : detail->neighbours)
                each.row({volts(one.adds), volts(one.height), number(one.farads / units.scale(Quantity::capacitance), std::max(options.digits, 5)), time(s.delays().transition_measure().to_table(one.ramp, rf)), name(one.net)});
            behind += each.text();
        }
        out.tables = table.text();
        if (shown < all.size())
            out.tables += std::format("{} more; -count shows more of them\n\n", all.size() - shown);
        if (!behind.empty())
            out.tables += std::format("Neighbours, with couplings in {}\n\n", units.name(Quantity::capacitance)) + behind;
        return out;
    }
}
