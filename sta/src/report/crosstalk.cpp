#include "report/crosstalk.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/table.hpp"
#include "report/version.hpp"
#include "sdc/args.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <tuple>
#include <vector>

namespace sta::report
{
    namespace
    {
        using namespace delaycalc;
        using netlist::Index;
        using util::Quantity;

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                s.flags.push_back({.name = "-scenarios", .type = T::list});
                s.flags.push_back({.name = "-check", .type = T::string});
                for (const char *flag : {"-count", "-digits"})
                    s.flags.push_back({.name = flag, .type = T::integer});
                return s;
            }();
            return out;
        }

        struct Scenario
        {
            std::string name;
            bool setup, hold;
            std::shared_ptr<const search::Slacks> slacks;
            Engine::CrosstalkDetails details;

            const DelayCalc &delays() const { return *slacks->arrivals().clocks().delays_ptr(); }
        };

        // A net's load and transition with the largest change.
        struct Worst
        {
            const Scenario *scenario;
            graph::EdgeId edge;
            int rf;
            double delay, slew;
        };

        std::vector<Worst> worst_nets(const std::vector<Scenario> &scenarios, int mm)
        {
            std::map<Index, Worst> nets;
            for (const Scenario &s : scenarios)
            {
                if (!(mm == late ? s.setup : s.hold))
                    continue;
                const graph::TimingGraph &graph = s.delays().graph();
                for (const CrosstalkDelta &d : *s.delays().crosstalk_ptr())
                    for (int rf : {rise, fall})
                    {
                        if (d.delay[mm][rf] == 0)
                            continue;
                        const Index net = graph.netlist().pins()[graph.vertices()[graph.edges()[d.edge].from].pin].net;
                        const Worst here{&s, d.edge, rf, d.delay[mm][rf], d.slew[mm][rf]};
                        const auto [at, added] = nets.try_emplace(net, here);
                        if (!added && std::abs(here.delay) > std::abs(at->second.delay))
                            at->second = here;
                    }
            }
            std::vector<Worst> out;
            for (const auto &[net, worst] : nets)
                out.push_back(worst);
            // The same for equal ones: by net.
            std::ranges::stable_sort(out, std::ranges::greater(), [](const Worst &w) { return std::abs(w.delay); });
            return out;
        }

        // The neighbour whose noise is highest, and how many there are.
        std::pair<std::string, std::size_t> neighbours(const si::CaseDetail &detail, const netlist::FlatNetlist &n)
        {
            std::string name;
            double most = -1;
            for (std::size_t i = 0; i < detail.aggressors.size(); ++i)
                if (const double height = detail.pulses[i].peak * detail.aggressors[i].swing; height > most)
                {
                    most = height;
                    const Index net = detail.aggressors[i].from.net;
                    name = net == netlist::none ? "(unknown)" : n.nets()[net].name;
                }
            return {name, detail.aggressors.size()};
        }
    }

    Result<std::string> crosstalk_nets(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        std::vector<std::string> words{"sta_crosstalk_nets"};
        words.insert(words.end(), args.begin(), args.end());
        const auto parsed = sdc::parse(spec(), words, util::UserUnits());
        if (!parsed)
            return std::unexpected(parsed.error());
        if (parsed->has("-scenarios") && parsed->list("-scenarios").empty())
            return fail("STA-RPT-001", "-scenarios is empty");
        const std::string check = parsed->text("-check", "setup");
        if (check != "setup" && check != "hold" && check != "both")
            return fail("STA-RPT-001", std::format("-check {}: expected one of setup, hold, both", check));
        const std::int64_t count = parsed->integer("-count", 10);
        if (count < 1)
            return fail("STA-RPT-001", std::format("-count {}: expected 1 or more", count));
        const le::StaAnalysisData options = model::options(root);
        const std::int64_t digits = parsed->integer("-digits", options.report_significant_digits);
        if (digits < 0 || digits > 15)
            return fail("STA-RPT-001", std::format("-digits {}: expected 0 to 15", digits));
        const auto ids = model::timed_scenarios(root, parsed->list("-scenarios"));
        if (!ids)
            return std::unexpected(ids.error());

        std::vector<Scenario> scenarios;
        std::string names, off;
        for (const le::StaScenarioId id : *ids)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(id);
            const auto failed = [&](const Error &error) { return fail(error.id, std::format("scenario {}: {}", data.name, error.text)); };
            auto slacks = engine.slacks(view, id);
            if (!slacks)
                return failed(slacks.error());
            auto details = engine.crosstalk_details(view, id);
            if (!details)
                return failed(details.error());
            std::string &list = *details ? names : off;
            list += (list.empty() ? "" : ", ") + data.name;
            if (*details)
                scenarios.push_back({data.name, data.setup, data.hold, std::move(*slacks), std::move(*details)});
        }
        if (scenarios.empty())
            return fail("STA-RPT-006", std::format("no crosstalk is worked out for {}", off));

        const le::StaModeData &mode = *root.get_sta_mode(root.get_sta_scenario(ids->front())->mode);
        const double time = model::shown_unit(Quantity::time, mode, view.user_units());
        util::UserUnits units;
        units.set_scale(Quantity::time, time);
        const netlist::FlatNetlist &n = scenarios.front().delays().graph().netlist();
        std::string out = "sta_crosstalk_nets";
        if (!args.empty())
            out += " " + util::join_tcl_list({args.begin(), args.end()});
        out += std::format("\nDesign {}, scenario{} {}, times in {}\nsta {}, {}\n", n.top_name(), scenarios.size() > 1 ? "s" : "", names, units.name(Quantity::time), version,
                           date);
        if (!off.empty())
            out += std::format("Without crosstalk: {}\n", off);
        const auto value = [&](double x) { return std::isfinite(x) ? number(x / time, static_cast<int>(digits)) : std::string("-"); };
        for (const int mm : {late, early})
        {
            if (check == (mm == late ? "hold" : "setup"))
                continue;
            const std::vector<Worst> nets = worst_nets(scenarios, mm);
            const std::size_t shown = std::min(nets.size(), static_cast<std::size_t>(count));
            const std::string title = std::format("{}: crosstalk makes {} net{} {}", mm == late ? "Setup" : "Hold", nets.size(), nets.size() == 1 ? "" : "s", mm == late ? "slower" : "faster");
            if (!shown)
            {
                out += "\n" + title + "\n";
                continue;
            }
            std::vector<Column> columns;
            for (const char *title : {"Delay", "Slew", "Slack"})
                columns.push_back({.title = title, .number = true, .min_width = 6});
            columns.push_back({.title = "Edge"});
            columns.push_back({.title = "Neighbours", .number = true});
            if (scenarios.size() > 1)
                columns.push_back({.title = "Scenario"});
            for (const char *title : {"Net", "Load", "Strongest neighbour"})
                columns.push_back({.title = title});
            Table table(std::move(columns));
            table.section(title);
            for (const Worst &w : std::span(nets).first(shown))
            {
                const DelayCalc &delays = w.scenario->delays();
                const graph::Edge &edge = delays.graph().edges()[w.edge];
                const auto detail = w.scenario->details(w.edge, mm, w.rf);
                if (!detail)
                    return std::unexpected(detail.error());
                const auto [strongest, many] = neighbours(*detail, n);
                const Index to = delays.graph().vertices()[edge.to].pin;
                std::vector<std::string> cells{value(w.delay), value(delays.transition_measure().to_table(w.slew, w.rf)), value(w.scenario->slacks->slack(edge.to, mm)),
                                               w.rf == rise ? "rise" : "fall", std::to_string(many)};
                if (scenarios.size() > 1)
                    cells.push_back(w.scenario->name);
                cells.insert(cells.end(), {n.nets()[n.pins()[to].net].name, n.pin_name(to), strongest});
                table.row(std::move(cells));
            }
            out += "\n" + table.text();
            if (shown < nets.size())
                out += std::format("{} more; -count shows more of them\n", nets.size() - shown);
        }
        return out;
    }
}
