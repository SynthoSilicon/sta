#include "report/glitches.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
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
            const liberty::CompiledPin *lib = s.delays().lib_pin(s.receiver(g), early);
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

        std::vector<Scenario> scenarios;
        std::vector<std::string> names;
        std::vector<Reported> all;
        std::vector<Index> unheld;
        std::vector<si::CoupledNets> coupled;
        for (const le::StaScenarioId id : *ids)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(id);
            const auto nets = engine.coupled_nets(view, id);
            if (!nets)
                return fail(nets.error().id, std::format("scenario {}: {}", data.name, nets.error().text));
            if (!nets->coupled)
            {
                warn_uncoupled(engine, data.name, *nets);
                continue;
            }
            coupled.push_back(*nets);
            auto made = engine.glitches(view, id, regions);
            if (!made)
                return fail(made.error().id, std::format("scenario {}: {}", data.name, made.error().text));
            scenarios.push_back({data.name, std::move(*made)});
            names.push_back(data.name);
            const Scenario &s = scenarios.back();
            for (const Glitch &g : s.glitches->all())
                if (!parsed->has("-endpoints") || at_endpoint(s, g))
                    all.push_back({s.receiver(g), type(g), scenarios.size() - 1, &g});
            unheld.insert(unheld.end(), s.glitches->unheld().begin(), s.glitches->unheld().end());
        }

        if (scenarios.empty())
            return "";

        const le::StaModeData &mode = *root.get_sta_mode(root.get_sta_scenario(ids->front())->mode);
        util::UserUnits units;
        for (const Quantity q : {Quantity::time, Quantity::capacitance})
            units.set_scale(q, model::shown_unit(q, mode, view.user_units()));
        const netlist::FlatNetlist &n = scenarios.front().delays().graph().netlist();
        std::string out = header("sta_glitches", args, n.top_name(), names, std::format("heights in V, times in {}", units.name(Quantity::time)), date);
        out += "Nets with coupling capacitances: ";
        const bool alike = std::ranges::all_of(coupled, [&](const si::CoupledNets &c) { return c == coupled.front(); });
        for (std::size_t i = 0; i < (alike ? 1 : coupled.size()); ++i)
        {
            const si::CoupledNets &c = coupled[i];
            out += std::format("{}{} of {}{}{}", i ? "; " : "", c.coupled, c.nets, alike ? "" : " in " + names[i],
                               c.estimated ? std::format(" ({} more only an estimate's, not used)", c.estimated) : "");
        }
        out += "\n\n";
        const auto volts = [&](double x) { return std::isfinite(x) ? number(x, *decimals) : std::string("none"); };
        const auto time = [&](double x) { return number(x / units.scale(Quantity::time), *decimals); };

        // Each receiver's worst of each type, then of all.
        const auto key = [](const Reported &r) { return std::tuple(r.pin, r.type, r.glitch->slack(), r.scenario, r.glitch->edge); };
        std::ranges::sort(all, {}, key);
        const auto repeated = std::ranges::unique(all, {}, [](const Reported &r) { return std::pair(r.pin, r.type); });
        all.erase(repeated.begin(), repeated.end());
        std::array<std::size_t, type_names.size()> failing{}, checked{};
        std::array<double, type_names.size()> least;
        least.fill(std::numeric_limits<double>::infinity());
        for (const Reported &r : all)
        {
            ++checked[r.type];
            failing[r.type] += r.glitch->slack() < 0;
            least[r.type] = std::min(least[r.type], r.glitch->slack());
        }
        Table summary({{.title = "Fail", .number = true, .min_width = 6}, {.title = "Receivers", .number = true}, {.title = "Worst slack", .number = true}, {.title = "Glitch"}});
        summary.section("Summary: receivers with a glitch");
        for (std::size_t t = 0; t < type_names.size(); ++t)
            if ((*types)[t])
                summary.row({std::to_string(failing[t]), std::to_string(checked[t]), checked[t] ? volts(least[t]) : "-", type_names[t]});
        out += summary.text();
        std::ranges::sort(unheld);
        const auto twice = std::ranges::unique(unheld);
        unheld.erase(twice.begin(), twice.end());
        if (!unheld.empty())
            out += std::format("Not checked: {} net{}, such as {}, whose driver doesn't say how strongly it holds {}.\n\n", unheld.size(), unheld.size() == 1 ? "" : "s", n.nets()[unheld.front()].name,
                               unheld.size() == 1 ? "it" : "them");

        std::ranges::sort(all, {}, [](const Reported &r) { return std::tuple(r.pin, r.glitch->slack(), r.type); });
        const auto lesser = std::ranges::unique(all, {}, &Reported::pin);
        all.erase(lesser.begin(), lesser.end());
        const auto fails = static_cast<std::size_t>(std::ranges::count_if(all, [](const Reported &r) { return r.glitch->slack() < 0; }));
        if (!parsed->has("-with_passing"))
            std::erase_if(all, [](const Reported &r) { return !(r.glitch->slack() < 0); });
        const std::size_t shown = std::min(all.size(), *most);
        if (!shown)
            return out;
        std::ranges::partial_sort(all, all.begin() + static_cast<std::ptrdiff_t>(shown), {},
                                  [](const Reported &r) { return std::tuple(r.glitch->slack(), -r.glitch->height, r.pin); });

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
            table.row(std::move(cells));
            if (!parsed->has("-neighbours"))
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
                each.row({volts(one.adds), volts(one.height), number(one.farads / units.scale(Quantity::capacitance), std::max(*decimals, 5)), time(s.delays().transition_measure().to_table(one.ramp, rf)), name(one.net)});
            behind += each.text();
        }
        out += table.text();
        if (shown < all.size())
            out += std::format("{} more; -count shows more of them\n\n", all.size() - shown);
        if (!behind.empty())
            out += std::format("Neighbours, with couplings in {}\n\n", units.name(Quantity::capacitance)) + behind;
        return out;
    }
}
