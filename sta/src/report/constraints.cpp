#include "report/constraints.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "report/request.hpp"
#include "report/table.hpp"
#include "sdc/exceptions.hpp"
#include "search/constants.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <memory>
#include <vector>

namespace sta::report
{
    namespace
    {
        using graph::VertexId;
        using search::ArcCut;
        using search::Constant;
        using util::Quantity;

        std::string lower(std::string_view text)
        {
            std::string out(text);
            std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }

        std::string transitions(le::StaRiseFall rf) { return rf == le::StaRiseFall::BOTH ? "" : rf == le::StaRiseFall::RISE ? " rise" : " fall"; }

        // "from a, b through n1 to c": the paths an exception names.
        std::string paths_of(const le::Root &root, le::StaExceptionId id)
        {
            std::string out;
            for (const le::StaExceptionPointData *p : sdc::exception_points(root, id))
            {
                const char *role = p->role == le::StaPointRole::FROM ? "from " : p->role == le::StaPointRole::TO ? "to " : "through ";
                out += (out.empty() ? "" : " ") + std::string(role) + few(p->objects) + transitions(p->rf);
            }
            const le::StaRiseFall rf = root.get_sta_exception(id)->rf;
            return (out.empty() ? "all" : out) + (rf == le::StaRiseFall::BOTH ? "" : "," + transitions(rf) + " at the end");
        }

        // "3 more; -count shows more of them".
        std::string rest(std::size_t all, std::size_t shown) { return shown < all ? std::format("{} more; -count shows more of them\n\n", all - shown) : ""; }
    }

    Result<std::string> exceptions(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        static const sdc::ArgSpec spec = request_spec({{.name = "-unused", .type = sdc::ArgType::flag}, {.name = "-count", .type = sdc::ArgType::integer}});
        const auto r = request(engine, view, spec, "sta_exceptions", args);
        if (!r)
            return std::unexpected(r.error());
        const auto most = count(r->args, "-count", 10, 0);
        if (!most)
            return std::unexpected(most.error());
        const le::Root &root = view.root();
        const std::vector<le::StaModeId> modes = r->modes(root);
        std::string out = r->header("sta_exceptions", args, date);
        for (const le::StaModeId mode : modes)
        {
            const std::string &name = root.get_sta_mode(mode)->name;
            const auto timed = engine.slacks(view, r->scenario_of(root, mode));
            if (!timed)
                return fail(timed.error().id, std::format("mode {}: {}", name, timed.error().text));
            // The same timing, for setup and hold, but that false paths go on.
            search::SlackInputs in = (*timed)->inputs();
            search::ArrivalOptions options = in.arrivals->options();
            options.every_exception = true;
            const auto arrivals = search::Arrivals::run(root, in.arrivals->clocks_ptr(), options, &engine.executor(), nullptr);
            if (!arrivals)
                return std::unexpected(arrivals.error());
            in.arrivals = *arrivals;
            in.setup = in.hold = true;
            in.crpr = false;
            const auto slacks = search::Slacks::run(root, in, &engine.executor(), nullptr);
            if (!slacks)
                return std::unexpected(slacks.error());

            const search::Exceptions &all = (*arrivals)->exceptions();
            const std::vector<search::ExceptionUse> uses = (*slacks)->exception_uses();
            std::vector<std::size_t> listed;
            for (std::size_t i = 0; i < uses.size(); ++i)
                if (!r->args.has("-unused") || !uses[i].decided)
                    listed.push_back(i);
            const std::string of = modes.size() > 1 ? " of mode " + name : "";
            if (listed.empty())
            {
                out += uses.empty() ? std::format("There are no exceptions{}.\n\n", of) : std::format("Every one of the {} exceptions{} decides the timing of some path.\n\n", uses.size(), of);
                continue;
            }
            const std::size_t shown = std::min(listed.size(), *most);
            const bool sources = std::ranges::any_of(listed, [&](std::size_t i) { return !root.get_sta_exception(all.all()[i].id)->source.empty(); });
            std::vector<Column> columns{{.title = "Ends", .number = true}, {.title = "Decided", .number = true}, {.title = "Kind"}, {.title = "Value", .number = true}, {.title = "For"}};
            if (sources)
                columns.push_back({.title = "Set at"});
            columns.push_back({.title = "Paths"});
            Table table(std::move(columns));
            table.section((r->args.has("-unused") ? "Exceptions that decide nothing" : "Exceptions") + of + std::format(": {}", listed.size()));
            for (const std::size_t i : std::span(listed).first(shown))
            {
                const le::StaExceptionData &d = *root.get_sta_exception(all.all()[i].id);
                using K = le::StaExceptionKind;
                std::string kind, value;
                switch (d.kind)
                {
                case K::FALSE_PATH:
                    kind = "false path";
                    break;
                case K::MULTICYCLE:
                    kind = d.start ? "multicycle, of the start's clock" : d.end ? "multicycle, of the end's clock" : "multicycle";
                    value = std::to_string(d.multiplier);
                    break;
                case K::MAX_DELAY:
                    kind = "maximum delay";
                    value = r->time(d.value);
                    break;
                case K::MIN_DELAY:
                    kind = "minimum delay";
                    value = r->time(d.value);
                    break;
                case K::GROUP_PATH:
                    kind = d.default_group ? "default path group" : "path group " + d.group;
                    break;
                }
                if (d.ignore_clock_latency)
                    kind += ", no clock latency";
                const char *analyses = d.kind == K::MAX_DELAY ? "setup" : d.kind == K::MIN_DELAY ? "hold" : d.setup_hold == le::StaSetupHold::SETUP ? "setup" : d.setup_hold == le::StaSetupHold::HOLD ? "hold" : "both";
                std::vector<std::string> cells{std::to_string(uses[i].matched), std::to_string(uses[i].decided), std::move(kind), std::move(value), analyses};
                if (sources)
                    cells.push_back(d.source);
                cells.push_back(paths_of(root, all.all()[i].id));
                table.row(std::move(cells));
            }
            if (shown)
                out += table.text();
            else
                out += std::format("Exceptions{}: {}\n\n", of, listed.size());
            if (shown)
                out += rest(listed.size(), shown);
            for (const auto &[title, items] : {std::pair("Objects no path starts or ends at", &all.ignored()), std::pair("Exceptions with objects that are no longer in the design", &all.unresolved())})
            {
                if (items->empty())
                    continue;
                out += std::format("{}{}: {}\n", title, of, items->size());
                for (const std::string &item : std::span(*items).first(std::min(items->size(), *most)))
                    out += "  " + item + "\n";
                out += "\n";
            }
        }
        return out;
    }

    Result<std::string> constants(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        static const sdc::ArgSpec spec = request_spec({{.name = "-count", .type = sdc::ArgType::integer}}, {}, false);
        const auto r = request(engine, view, spec, "sta_constants", args);
        if (!r)
            return std::unexpected(r.error());
        const auto most = count(r->args, "-count", 10, 0);
        if (!most)
            return std::unexpected(most.error());
        const le::Root &root = view.root();
        const std::vector<le::StaModeId> modes = r->modes(root);
        const auto cells = engine.leaf_cells(view);
        if (!cells)
            return std::unexpected(cells.error());

        std::string tables;
        Table summary({{.title = "Pins", .number = true, .min_width = 6}, {.title = "Constant by"}});
        for (const le::StaModeId mode : modes)
        {
            const auto network = engine.clock_network(view, mode);
            if (!network)
                return std::unexpected(network.error());
            const graph::TimingGraph &graph = (*network)->graph();
            const auto pin = [&](VertexId v) { return graph.vertices()[v].pin; };
            const auto name = [&](VertexId v) { return r->netlist->pin_name(pin(v)); };
            std::vector<Constant> all = search::constants(root, **network);
            // A pin that drives and loads its net has two vertices.
            all.erase(std::ranges::unique(all, [&](const Constant &a, const Constant &b) { return pin(a.vertex) == pin(b.vertex); }).begin(), all.end());

            // What was given first, then the ties; then what they lead to.
            constexpr std::array<const char *, 4> origins{"set_case_analysis or set_logic", "tie cell", "logic and nets from those", "isolation in the power state"};
            const std::string of = modes.size() > 1 ? " in mode " + root.get_sta_mode(mode)->name : "";
            summary.section("Constant pins" + of);
            for (std::size_t k = 0; k < origins.size(); ++k)
            {
                std::vector<const Constant *> here;
                for (const Constant &c : all)
                    if (static_cast<std::size_t>(c.origin) == k)
                        here.push_back(&c);
                if (here.empty() && k == static_cast<std::size_t>(Constant::Origin::power))
                    continue; // most modes have no power state
                summary.row({std::to_string(here.size()), origins[k]});
                if (here.empty() || !*most)
                    continue;
                const std::size_t shown = std::min(here.size(), *most);
                Table table({{.title = "Value"}, {.title = k == 2 ? "Comes from" : "By"}, {.title = "Pin"}});
                table.section(origins[k] + of);
                for (const Constant *c : std::span(here).first(shown))
                {
                    std::string from;
                    if (c->origin == Constant::Origin::given)
                    {
                        const le::StaCaseAnalysisData &d = *root.get_sta_case_analysis(c->by);
                        from = (d.logic ? "set_logic" : "set_case_analysis") + (d.source.empty() ? "" : " at " + d.source);
                    }
                    else if (c->origin == Constant::Origin::tie)
                    {
                        const liberty::CompiledCell *cell = (*cells)->leaves[r->netlist->pins()[pin(c->vertex)].instance].cell;
                        from = cell ? cell->name : "";
                    }
                    else if (c->origin == Constant::Origin::power)
                        from = root.get_sta_mode(mode)->power_state;
                    else
                    {
                        for (const VertexId v : c->from)
                            from += (from.empty() ? "" : ", ") + name(v);
                        from += c->more ? " and more" : "";
                    }
                    const auto &arcs = *(*network)->arcs_ptr();
                    table.row({c->value ? (*c->value ? "1" : "0") : arcs.makes(c->vertex, delaycalc::rise) ? "rise only" : "fall only", std::move(from), name(c->vertex)});
                }
                tables += table.text() + rest(here.size(), shown);
            }
        }
        return r->header("sta_constants", args, date, "") + summary.text() + tables;
    }

    Result<std::string> cut_arcs(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        constexpr std::array<const char *, 6> reasons{"disabled", "constant", "condition", "loop", "off", "preset_clear"};
        constexpr std::array<const char *, 6> meaning{"by set_disable_timing", "one of its pins is constant", "constants at other pins, or a pin that makes one transition only, leave nothing to pass",
                                                      "a combinational loop is cut there", "the supply of one of its pins is off in the mode's power state",
                                                      "preset and clear arcs, without async_pin_to_output_paths"};
        static const sdc::ArgSpec spec = request_spec({{.name = "-reasons", .type = sdc::ArgType::list}, {.name = "-count", .type = sdc::ArgType::integer}}, {}, false);
        const auto r = request(engine, view, spec, "sta_cut_arcs", args);
        if (!r)
            return std::unexpected(r.error());
        const auto most = count(r->args, "-count", 10, 0);
        if (!most)
            return std::unexpected(most.error());
        auto wanted = chosen(r->args, "-reasons", reasons);
        if (!wanted)
            return std::unexpected(wanted.error());
        if (!r->args.has("-reasons"))
            wanted->fill(true);
        const le::Root &root = view.root();
        const std::vector<le::StaModeId> modes = r->modes(root);
        const auto cells = engine.leaf_cells(view);
        if (!cells)
            return std::unexpected(cells.error());

        std::string tables;
        Table summary({{.title = "Arcs", .number = true, .min_width = 6}, {.title = "Reason"}, {.title = "Meaning"}});
        for (const le::StaModeId mode : modes)
        {
            const auto network = engine.clock_network(view, mode);
            if (!network)
                return std::unexpected(network.error());
            const graph::TimingGraph &graph = (*network)->graph();
            const netlist::FlatNetlist &n = *r->netlist;
            const auto power = engine.power_state(view, mode);
            if (!power)
                return std::unexpected(power.error());
            const search::ArcCuts cuts = search::ModeArcs::cuts(root, (*network)->sdc_ptr().get(), graph, **cells, model::options(root).async_pin_to_output_paths, power->get());
            const search::ModeArcs &arcs = *(*network)->arcs_ptr();
            const auto name = [&](VertexId v) { return n.pin_name(graph.vertices()[v].pin); };
            const auto type_of = [&](netlist::Index instance, int arc) { return lower(le::to_string(n.instances()[instance].shape->arcs[static_cast<std::size_t>(arc)].timing_type)); };
            const std::string of = modes.size() > 1 ? " in mode " + root.get_sta_mode(mode)->name : "";
            summary.section("Arcs that aren't timed" + of);
            for (std::size_t k = 0; k < reasons.size(); ++k)
            {
                if (!(*wanted)[k])
                    continue;
                const auto why = static_cast<ArcCut::Why>(k + 1);
                if (why == ArcCut::Why::off && !*power && !r->args.has("-reasons"))
                    continue; // most modes have no power state
                std::size_t found = 0;
                const bool detail = why == ArcCut::Why::disabled || why == ArcCut::Why::constant;
                std::vector<Column> columns;
                if (detail)
                    columns.push_back({.title = why == ArcCut::Why::constant ? "Constant" : "Set on"});
                columns.push_back({.title = "Type"});
                columns.push_back({.title = "Arc"});
                Table table(std::move(columns));
                const auto row = [&](const ArcCut &cut, std::string type, std::string arc)
                {
                    if (found++ >= *most)
                        return;
                    std::vector<std::string> out;
                    if (why == ArcCut::Why::constant)
                        out.push_back(std::format("{} at {}", *arcs.value(cut.pin) ? 1 : 0, name(cut.pin)));
                    if (why == ArcCut::Why::disabled)
                    {
                        const le::StaDisableTimingData &d = *root.get_sta_disable_timing(cut.by);
                        out.push_back(few(d.objects) + (d.from_pin.empty() ? "" : " from " + d.from_pin) + (d.to_pin.empty() ? "" : " to " + d.to_pin) +
                                      (d.source.empty() ? "" : " at " + d.source));
                    }
                    out.push_back(std::move(type));
                    out.push_back(std::move(arc));
                    table.row(std::move(out));
                };
                table.section(reasons[k] + of);
                for (graph::EdgeId e = 0; e < cuts.edges.size(); ++e)
                    if (cuts.edges[e].why == why)
                    {
                        const graph::Edge &edge = graph.edges()[e];
                        const netlist::FlatPin &from = n.pins()[graph.vertices()[edge.from].pin];
                        const bool net = edge.kind == graph::EdgeKind::net;
                        row(cuts.edges[e], net ? "net" : type_of(from.instance, edge.arc), name(edge.from) + " -> " + (net ? name(edge.to) : n.pins()[graph.vertices()[edge.to].pin].name));
                    }
                for (std::uint32_t c = 0; c < cuts.checks.size(); ++c)
                    if (cuts.checks[c].why == why)
                    {
                        const graph::CheckArc &check = graph.checks()[c];
                        row(cuts.checks[c], type_of(check.instance, check.arc),
                            check.related == graph::none ? name(check.constrained) : name(check.related) + " -> " + n.pins()[graph.vertices()[check.constrained].pin].name);
                    }
                summary.row({std::to_string(found), reasons[k], meaning[k]});
                if (found && *most)
                    tables += table.text() + rest(found, std::min(found, *most));
            }
        }
        return r->header("sta_cut_arcs", args, date, "") + summary.text() + tables;
    }

    Result<std::string> units(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        static const sdc::ArgSpec spec = request_spec({}, {}, false);
        const auto r = request(engine, view, spec, "sta_units", args);
        if (!r)
            return std::unexpected(r.error());
        const le::Root &root = view.root();
        const std::vector<le::StaModeId> modes = r->modes(root);
        Table table({{.title = "Reports"}, {.title = "SDC"}, {.title = "Quantity"}});
        for (const le::StaModeId id : modes)
        {
            const le::StaModeData &mode = *root.get_sta_mode(id);
            const util::UserUnits sdc = model::mode_units(mode);
            table.section(modes.size() > 1 ? "Units of mode " + mode.name : "Units");
            for (const auto &[quantity, name] : {std::pair(Quantity::time, "time"), std::pair(Quantity::capacitance, "capacitance"), std::pair(Quantity::resistance, "resistance"),
                                                 std::pair(Quantity::voltage, "voltage"), std::pair(Quantity::current, "current"), std::pair(Quantity::power, "power")})
                // Voltages are in volts everywhere, and no report has a current or a power.
                table.row({quantity == Quantity::voltage                                         ? "V"
                           : quantity == Quantity::current || quantity == Quantity::power ? "-"
                                                                                                 : util::format_unit(model::shown_unit(quantity, mode, view.user_units()), quantity),
                           sdc.name(quantity), name});
        }
        return r->header("sta_units", args, date, "") + table.text();
    }
}
