#include "report/clocks.hpp"

#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/path_names.hpp"
#include "report/path_selection.hpp"
#include "report/request.hpp"
#include "report/table.hpp"
#include "search/clock_groups.hpp"
#include "search/crpr.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace sta::report
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::fall;
        using delaycalc::late;
        using delaycalc::rise;
        using graph::EdgeId;
        using graph::VertexId;
        using search::Clock;
        using search::ClockArrivals;
        using search::ClockNetwork;
        using search::ClockPoint;
        using search::Crpr;
        using util::Quantity;

        // Which transitions at each vertex make a register or latch there do something.
        struct Triggers
        {
            // Bit per transition: its output follows; data is checked there, by early/late.
            std::vector<std::uint8_t> launch, capture[2];

            explicit Triggers(const ClockNetwork &network)
            {
                const graph::TimingGraph &graph = network.graph();
                const search::ModeArcs &arcs = *network.arcs_ptr();
                const auto &instances = graph.netlist().instances();
                launch.assign(graph.vertices().size(), 0);
                capture[early] = capture[late] = launch;
                using T = le::LibertyTimingType;
                for (EdgeId e = 0; e < graph.edges().size(); ++e)
                    if (const graph::Edge &edge = graph.edges()[e]; !edge.removed && network.edge_kind(e) == search::ClockEdge::sequential)
                        launch[edge.from] |= instances[graph.netlist().pins()[graph.vertices()[edge.from].pin].instance].shape->arcs[static_cast<std::size_t>(edge.arc)].timing_type ==
                                                     T::RISING_EDGE
                                                 ? 1u << rise
                                                 : 1u << fall;
                for (std::uint32_t c = 0; c < graph.checks().size(); ++c)
                {
                    const graph::CheckArc &check = graph.checks()[c];
                    if (check.related == graph::none || arcs.check_disabled(c))
                        continue;
                    const auto mark = [&](int mm, unsigned bits) { capture[mm][check.related] |= static_cast<std::uint8_t>(bits); };
                    switch (instances[check.instance].shape->arcs[static_cast<std::size_t>(check.arc)].timing_type)
                    {
                    case T::SETUP_RISING:
                    case T::RECOVERY_RISING:
                        mark(late, 1u << rise);
                        break;
                    case T::SETUP_FALLING:
                    case T::RECOVERY_FALLING:
                        mark(late, 1u << fall);
                        break;
                    case T::HOLD_RISING:
                    case T::REMOVAL_RISING:
                        mark(early, 1u << rise);
                        break;
                    case T::HOLD_FALLING:
                    case T::REMOVAL_FALLING:
                        mark(early, 1u << fall);
                        break;
                    default:
                        break;
                    }
                }
            }
            bool any(VertexId v, int rf) const { return (launch[v] | capture[early][v] | capture[late][v]) & (1u << rf); }
        };

        std::string clock_edge(const Clock &clock, int edge) { return clock.name + " " + edge_name(edge); }

        std::string how_made(const le::StaClockData &d, const Request &a)
        {
            std::string out;
            if (d.combinational)
                out = "the same edges";
            else if (!d.edges.empty())
            {
                out = "edges";
                for (const int e : d.edges)
                    out += std::format(" {}", e);
                if (std::ranges::any_of(d.edge_shift, [](double x) { return x != 0; }))
                {
                    out += ", moved by";
                    for (const double x : d.edge_shift)
                        out += " " + a.time(x);
                }
            }
            else if (d.multiply_by > 1)
                out = std::format("multiplied by {}{}", d.multiply_by, d.duty_cycle > 0 ? std::format(", {:g} % high", d.duty_cycle) : "");
            else
                out = d.divide_by > 1 ? std::format("divided by {}", d.divide_by) : "the same edges";
            if (d.preinvert)
                out += ", from the inverted master";
            if (d.invert)
                out += ", inverted";
            return out;
        }
    }

    Result<std::string> clocks(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        static const sdc::ArgSpec spec = request_spec({{.name = "-clocks", .type = sdc::ArgType::list}});
        const auto a = request(engine, view, spec, "sta_clocks", args);
        if (!a)
            return std::unexpected(a.error());
        const le::Root &root = view.root();

        const std::vector<le::StaModeId> modes = a->modes(root);
        Table all({{.title = "Period", .number = true, .min_width = 6}, {.title = "Edges"}, {.title = "Delays"}, {.title = "Pins", .number = true}, {.title = "Sources"}, {.title = "Clock"}});
        Table made({{.title = "Made from its master"}, {.title = "Master"}, {.title = "Through"}, {.title = "Clock"}});
        bool any = false, any_made = false;
        for (const le::StaModeId mode : modes)
        {
            const auto network = engine.clock_network(view, mode);
            if (!network)
                return std::unexpected(network.error());
            const ClockNetwork &n = **network;
            const auto name = [&](VertexId v) { return a->netlist->pin_name(n.graph().vertices()[v].pin); };
            const std::string in = modes.size() > 1 ? std::format(" in mode {}", root.get_sta_mode(mode)->name) : "";
            bool titled = false, made_titled = false;
            for (std::size_t c = 0; c < n.clocks().size(); ++c)
            {
                const Clock &clock = n.clocks()[c];
                if (!a->wants(clock.name, mode))
                    continue;
                if (!std::exchange(titled, true))
                    all.section("Clocks" + in);
                any = true;
                std::string edges;
                for (const double t : clock.waveform)
                    edges += (edges.empty() ? "" : " ") + a->time(t);
                std::size_t pins = 0, computed = 0;
                for (const ClockPoint &p : n.points(static_cast<int>(c)))
                {
                    pins += p.sink;
                    computed += p.sink && p.propagated;
                }
                std::vector<std::string> sources;
                for (const VertexId v : clock.sources)
                    sources.push_back(name(v));
                all.row({clock.valid ? a->time(clock.period) : "-", clock.valid ? edges : "-",
                         clock.is_virtual()                                                    ? "-"
                         : (pins ? computed == pins : clock.propagated)                         ? "computed"
                         : computed                                                            ? std::format("computed to {}", computed)
                                                                                               : "ideal",
                         std::to_string(pins), sources.empty() ? "none (virtual)" : few(sources), clock.name});
                const le::StaClockData *d = root.get_sta_clock(clock.id);
                if (!clock.generated || !d)
                    continue;
                if (!std::exchange(made_titled, true))
                    made.section("Generated clocks" + in);
                any_made = true;
                made.row({how_made(*d, *a) + (clock.valid ? "" : " (which gives no edges)"),
                          clock.master >= 0 ? n.clocks()[static_cast<std::size_t>(clock.master)].name : "none",
                          clock.master_vertex == graph::none ? "-" : name(clock.master_vertex), clock.name});
            }
        }
        const std::string out = a->header("sta_clocks", args, date);
        if (!any)
            return out + "There are no clocks.\n\n";
        return out + all.text() + (any_made ? made.text() : "");
    }

    Result<std::string> clock_skew(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        static const sdc::ArgSpec spec = request_spec({{.name = "-clocks", .type = sdc::ArgType::list}, {.name = "-count", .type = sdc::ArgType::integer}});
        const auto a = request(engine, view, spec, "sta_clock_skew", args);
        if (!a)
            return std::unexpected(a.error());
        const auto most = count(a->args, "-count", 3, 0);
        if (!most)
            return std::unexpected(most.error());
        const le::Root &root = view.root();

        Table summary({{.title = "Earliest", .number = true}, {.title = "Latest", .number = true}, {.title = "Skew", .number = true, .min_width = 6}, {.title = "Pins", .number = true}, {.title = "Clock edge"}});
        std::string details;
        bool any = false;
        for (std::size_t s = 0; s < a->scenarios.size(); ++s)
        {
            const auto arrivals = engine.clock_arrivals(view, a->scenarios[s]);
            if (!arrivals)
                return fail(arrivals.error().id, std::format("scenario {}: {}", a->names[s], arrivals.error().text));
            const ClockArrivals &at = **arrivals;
            const ClockNetwork &n = at.network();
            const Triggers triggers(n);
            const std::string in = a->scenarios.size() > 1 ? " in " + a->names[s] : "";
            bool titled = false;
            for (int c = 0; c < static_cast<int>(n.clocks().size()); ++c)
            {
                const Clock &clock = n.clocks()[static_cast<std::size_t>(c)];
                if (!clock.valid || !a->wants(clock.name, root.get_sta_scenario(a->scenarios[s])->mode))
                    continue;
                for (const int edge : {rise, fall})
                {
                    struct Pin
                    {
                        VertexId v;
                        int point, rf;
                        double early, late;
                    };
                    std::vector<Pin> pins;
                    for (int p = 0; p < static_cast<int>(n.points(c).size()); ++p)
                    {
                        const ClockPoint &point = n.points(c)[static_cast<std::size_t>(p)];
                        for (const int rf : {rise, fall})
                            if (point.sink && point.reaches(edge, rf) && triggers.any(point.vertex, rf))
                                if (const Pin pin{point.vertex, p, rf, at.arrival(c, p, early, edge, rf), at.arrival(c, p, late, edge, rf)}; pin.early == pin.early && pin.late == pin.late)
                                    pins.push_back(pin);
                    }
                    if (pins.empty())
                        continue;
                    if (!std::exchange(titled, true))
                        summary.section("Skew" + in);
                    any = true;
                    const double first = std::ranges::min(pins, {}, &Pin::early).early, last = std::ranges::max(pins, {}, &Pin::late).late;
                    // (A pin may do something at both of its transitions.)
                    std::vector<VertexId> distinct;
                    for (const Pin &p : pins)
                        distinct.push_back(p.v);
                    std::ranges::sort(distinct);
                    distinct.erase(std::ranges::unique(distinct).begin(), distinct.end());
                    summary.row({a->time(first), a->time(last), a->time(last - first), std::to_string(distinct.size()), clock_edge(clock, edge)});
                    if (!*most)
                        continue;

                    Table table({{.title = "Early", .number = true, .min_width = 6}, {.title = "Late", .number = true, .min_width = 6}, {.title = "Cells", .number = true}, {.title = "Edge"}, {.title = "Pin"}});
                    const std::size_t shown = std::min(pins.size(), *most);
                    const auto list = [&](const std::string &title, auto before)
                    {
                        std::ranges::partial_sort(pins, pins.begin() + static_cast<std::ptrdiff_t>(shown), before);
                        table.section(title);
                        for (const Pin &p : std::span(pins).first(shown))
                        {
                            const auto way = at.way(c, p.point, late, edge, p.rf);
                            const auto cells = std::ranges::count_if(way, [&](const ClockArrivals::Step &step)
                                                                     { return step.edge != graph::none && n.graph().edges()[step.edge].kind == graph::EdgeKind::cell; });
                            table.row({a->time(p.early), a->time(p.late), std::to_string(cells), edge_name(p.rf), a->netlist->pin_name(n.graph().vertices()[p.v].pin)});
                        }
                    };
                    const std::string title = clock_edge(clock, edge) + in;
                    list(title + ", latest", [](const Pin &x, const Pin &y) { return std::tuple(-x.late, x.v, x.rf) < std::tuple(-y.late, y.v, y.rf); });
                    list(title + ", earliest", [](const Pin &x, const Pin &y) { return std::tuple(x.early, x.v, x.rf) < std::tuple(y.early, y.v, y.rf); });
                    details += table.text();
                }
            }
        }
        const std::string out = a->header("sta_clock_skew", args, date);
        return out + (any ? summary.text() + details : "No clock gets to a register.\n\n");
    }

    Result<std::string> shared_clock(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        using T = sdc::ArgType;
        static const sdc::ArgSpec spec = request_spec({{.name = "-from", .type = T::objects, .required = true}, {.name = "-to", .type = T::objects, .required = true}, {.name = "-check", .type = T::list}});
        const auto a = request(engine, view, spec, "sta_shared_clock", args);
        if (!a)
            return std::unexpected(a.error());
        const auto wanted = checks(a->args, {.setup = true, .hold = true}, CheckChoice::paths);
        if (!wanted)
            return std::unexpected(wanted.error());
        // One register, latch or clock pin.
        const auto pins = [&](const char *flag) -> Result<std::vector<netlist::Index>>
        {
            auto named = name_objects(view, *a->netlist, a->scenarios, flag, a->args.list(flag), false);
            if (!named)
                return std::unexpected(named.error());
            const auto &t = named->targets;
            if (!t.clocks.empty() || !named->mode_clocks.empty() || t.pins.size() + t.instances.size() != 1)
                return fail("STA-RPT-003", std::format("{}: name one register or clock pin", flag));
            if (!t.pins.empty())
                return t.pins;
            const netlist::FlatInstance &instance = a->netlist->instances()[t.instances.front()];
            std::vector<netlist::Index> out;
            for (netlist::Index p = 0; p < instance.pin_count; ++p)
                out.push_back(instance.first_pin + p);
            return out;
        };
        const auto from = pins("-from"), to = pins("-to");
        if (!from)
            return std::unexpected(from.error());
        if (!to)
            return std::unexpected(to.error());
        const le::StaAnalysisData options = model::options(view.root());

        std::string text;
        // Where a scenario's clocks don't do both; an error when that is all of them.
        std::string without;
        std::size_t timed = 0;
        for (std::size_t s = 0; s < a->scenarios.size(); ++s)
        {
            const auto arrivals = engine.clock_arrivals(view, a->scenarios[s]);
            if (!arrivals)
                return fail(arrivals.error().id, std::format("scenario {}: {}", a->names[s], arrivals.error().text));
            const ClockNetwork &n = (*arrivals)->network();
            const Triggers triggers(n);
            const search::ClocksApart apart(view.root(), n);
            const auto name = [&](VertexId v) { return a->netlist->pin_name(n.graph().vertices()[v].pin); };
            // Each clock's edges that trigger something at one of the pins.
            const auto edges = [&](const std::vector<netlist::Index> &of, const std::vector<std::uint8_t> &bits)
            {
                std::vector<Crpr::Pin> out;
                for (const netlist::Index p : of)
                {
                    const VertexId v = n.graph().vertex(p, false);
                    for (const ClockNetwork::At &at : n.at(v))
                        for (const int edge : {rise, fall})
                            for (const int rf : {rise, fall})
                                if (n.clocks()[static_cast<std::size_t>(at.clock)].valid && (bits[v] & (1u << rf)) &&
                                    n.points(at.clock)[static_cast<std::size_t>(at.point)].reaches(edge, rf))
                                    out.push_back({at.clock, at.point, edge, rf});
                }
                return out;
            };
            const auto launches = edges(*from, triggers.launch);
            const auto missing = [&](const char *what, const char *flag)
            {
                if (without.empty())
                    without = std::format("{}: {} {}", flag, what, a->args.list(flag).front());
                if (a->names.size() > 1)
                    text += std::format("In {}, {} {}.\n\n", a->names[s], what, a->args.list(flag).front());
            };
            if (launches.empty())
            {
                missing("no clock starts data at", "-from");
                continue;
            }
            const std::shared_ptr<Crpr> crpr = Crpr::build(*arrivals, options.crpr_mode == le::StaCrprMode::ANY, &engine.executor(), true);
            bool captures = false;
            for (const int mm : {late, early})
                for (const Crpr::Pin &capture : edges(*to, triggers.capture[mm]))
                {
                    captures = true;
                    if (!(mm == late ? wanted->setup : wanted->hold))
                        continue;
                    for (const Crpr::Pin &launch : launches)
                    {
                        const auto vertex = [&](const Crpr::Pin &p) { return n.points(p.clock)[static_cast<std::size_t>(p.point)].vertex; };
                        const auto clock = [&](const Crpr::Pin &p) -> const Clock & { return n.clocks()[static_cast<std::size_t>(p.clock)]; };
                        const std::string title = std::format("{}{}: {} at {} to {} at {}", check_side(mm), a->names.size() > 1 ? " in " + a->names[s] : "",
                                                              clock_edge(clock(launch), launch.edge), name(vertex(launch)), clock_edge(clock(capture), capture.edge), name(vertex(capture)));
                        Table table({{.title = "Late", .number = true, .min_width = 6}, {.title = "Early", .number = true, .min_width = 6}, {.title = "Difference", .number = true}, {.title = "Edge"}, {.title = "Pin"}});
                        table.section(title);
                        if (apart(launch.clock, capture.clock))
                        {
                            table.row({"", "", "", "", "(clocks that set_clock_groups keeps apart)"});
                            text += table.text();
                            continue;
                        }
                        // The launching clock is late for setup, the capturing one for hold.
                        Crpr::Way launching, capturing;
                        crpr->way(launch, mm, launching);
                        crpr->way(capture, 1 - mm, capturing);
                        const Crpr::Way &late_way = mm == late ? launching : capturing, &early_way = mm == late ? capturing : launching;
                        const auto shares = [&](const Crpr::Place &p) -> const Crpr::Place *
                        {
                            const auto found = std::ranges::find_if(early_way.places, [&](const Crpr::Place &q)
                                                                    { return p.same(q) && (p.rf == q.rf || options.crpr_mode == le::StaCrprMode::ANY); });
                            return found == early_way.places.end() ? nullptr : &*found;
                        };
                        double last = 0;
                        std::string at;
                        for (auto p = late_way.places.rbegin(); p != late_way.places.rend(); ++p)
                            if (const Crpr::Place *q = shares(*p))
                            {
                                last = p->arrival - q->arrival;
                                at = name(p->vertex);
                                table.row({a->time(p->arrival), a->time(q->arrival), a->time(last), p->rf == q->rf ? edge_name(p->rf) : "both", at});
                            }
                        // Hold compares one and the same edge, when it is of the same clock.
                        const double credit = crpr->credit(late_way, early_way, mm == early && launch.clock == capture.clock && launch.edge == capture.edge);
                        if (at.empty())
                        {
                            const bool other = std::ranges::any_of(late_way.places, [&](const Crpr::Place &p)
                                                                   { return std::ranges::any_of(early_way.places, [&](const Crpr::Place &q) { return p.same(q); }); });
                            table.row({"", "", "", "", other ? "(both go through pins, but with opposite edges: only crpr_mode any counts that)" : "(no pin that both go through)"});
                        }
                        text += table.text();
                        text.pop_back();
                        const auto end = [&](const Crpr::Pin &p, int side) { return a->time((*arrivals)->arrival(p.clock, p.point, side, p.edge, p.rf)); };
                        text += std::format("Launch {} at {}, capture {} at {}\n", end(launch, mm), name(vertex(launch)), end(capture, 1 - mm), name(vertex(capture)));
                        text += std::format("Credit {}{}{}\n\n", a->time(credit),
                                            !at.empty() && credit < last * (1 - 1e-9) ? ", as crosstalk or latency may differ between the two edges" : "",
                                            options.crpr_enabled ? "" : " (not in slacks: crpr_enabled is off)");
                    }
                }
            if (captures)
                ++timed;
            else
                missing("no clock checks data at", "-to");
        }
        if (!timed)
            return fail("STA-RPT-003", without);
        return a->header("sta_shared_clock", args, date) + text;
    }
}
