#include "report/paths.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/path_names.hpp"
#include "report/path_selection.hpp"
#include "report/table.hpp"
#include "results/snapshot.hpp"
#include "results/stored_path.hpp"
#include "search/paths.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>

namespace sta::report
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::fall;
        using delaycalc::late;
        using delaycalc::rise;
        using graph::VertexId;
        using netlist::FlatNetlist;
        using netlist::Index;
        using search::CheckKind;
        using search::Fanin;
        using search::PathPoint;
        using search::PulseCheck;
        using search::PulseKind;
        using search::PulseSource;
        using search::TimingPath;
        using util::Quantity;

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                add_selection_flags(s);
                // Paths of a snapshot are chosen already.
                for (const sdc::FlagSpec &flag : s.flags)
                    s.exclusive.push_back({"-stored", flag.name});
                s.exclusive.push_back({"-stored", "-slack_above"});
                s.exclusive.push_back({"-stored", "-split_by"});
                for (const char *flag : {"-stored", "-split_by", "-columns"})
                    s.flags.push_back({.name = flag, .type = T::list});
                s.flags.push_back({.name = "-digits", .type = T::integer});
                // In the report's units, which depend on -scenarios.
                s.flags.push_back({.name = "-slack_above", .type = T::real});
                for (const char *flag : {"-with_clocks", "-with_master_clocks", "-split_nets", "-list"})
                    s.flags.push_back({.name = flag, .type = T::flag});
                // A list has a line per path, with nothing to add to.
                for (const char *flag : {"-with_clocks", "-with_master_clocks", "-split_nets", "-columns"})
                    s.exclusive.push_back({"-list", flag});
                return s;
            }();
            return out;
        }

        struct Settings
        {
            bool setup = true, hold = true;
            std::uint8_t pulses = 0; // search::pulse_bit()s
            bool unconstrained = false;
            std::size_t count = 1, per_endpoint = 1;
            bool distinct_routes = false;
            le::StaPathRecalc recalc = le::StaPathRecalc::OFF;
            // The lists the paths are in, besides one per check.
            bool by_group = false, by_scenario = false;
            int digits = 3;
            bool list = false;
            bool clocks = false, master_clocks = false;
            bool split_nets = false, slew = false, load = false, derate = false, crosstalk = false, sigma = false;
            std::optional<double> below, above;
        };

        Result<Settings> settings(const sdc::ParsedArgs &args, const le::StaAnalysisData &options, double time)
        {
            Settings out;
            const auto check = checks(args, {.setup = true, .hold = true, .pulses = (1U << search::pulse_kinds) - 1, .unconstrained = options.time_unconstrained_data}, CheckChoice::unconstrained);
            if (!check)
                return std::unexpected(check.error());
            out.setup = check->setup;
            out.hold = check->hold;
            if (check->unconstrained && !options.time_unconstrained_data)
                return fail("STA-RPT-001", "-check unconstrained needs the option time_unconstrained_data");
            // They have no slack to choose by, and are in no path group.
            out.unconstrained = check->unconstrained && args.all_of({"-slack_below", "-slack_above", "-in_group"}).empty();
            // Those are at one pin of a clock, on no path from or through anything.
            if (args.all_of({"-from", "-rise_from", "-fall_from", "-through", "-rise_through", "-fall_through"}).empty())
                out.pulses = check->pulses;
            const auto split = chosen(args, "-split_by", std::array{"group", "scenario"});
            if (!split)
                return std::unexpected(split.error());
            out.by_group = (*split)[0];
            out.by_scenario = (*split)[1];
            const auto columns = chosen(args, "-columns", std::array{"slew", "load", "derate", "crosstalk", "sigma"});
            if (!columns)
                return std::unexpected(columns.error());
            out.slew = (*columns)[0];
            out.load = (*columns)[1];
            out.derate = (*columns)[2];
            out.crosstalk = (*columns)[3];
            out.sigma = (*columns)[4];
            const auto per_endpoint = report::count(args, "-per_endpoint", 1);
            if (!per_endpoint)
                return std::unexpected(per_endpoint.error());
            out.per_endpoint = *per_endpoint;
            const auto count = report::count(args, "-count", static_cast<std::int64_t>(*per_endpoint));
            if (!count)
                return std::unexpected(count.error());
            out.count = *count;
            const auto digits = report::digits(args, options);
            if (!digits)
                return std::unexpected(digits.error());
            out.digits = *digits;
            out.distinct_routes = args.has("-distinct_routes");
            const auto recalc = path_recalc(args, options);
            if (!recalc)
                return std::unexpected(recalc.error());
            out.recalc = *recalc;
            out.list = args.has("-list");
            out.master_clocks = args.has("-with_master_clocks");
            out.clocks = args.has("-with_clocks") || out.master_clocks;
            // A cell and the net before it can have different derates, so each
            // delay needs a row of its own.
            out.split_nets = args.has("-split_nets") || out.derate;
            if (args.has("-slack_below"))
                out.below = args.number("-slack_below") * time;
            if (args.has("-slack_above"))
                out.above = args.number("-slack_above") * time;
            return out;
        }

        // One scenario's timing, and what it is reported in.
        struct Scenario
        {
            le::StaScenarioId id;
            std::string name;
            le::StaModeId mode;
            bool setup, hold; // what it is analysed for
            std::shared_ptr<const search::Slacks> slacks;
        };
        struct Reported
        {
            std::string scenario;
            std::shared_ptr<const PathNames> names;
            TimingPath path;
        };
        struct ReportedPulse
        {
            std::string scenario;
            NamedPulse pulse;
        };
        // One that may be among the worst.
        struct FoundPulse
        {
            const Scenario *scenario;
            std::shared_ptr<const LiveNames> names;
            PulseCheck check;
        };
        // Checks of one kind printed together, worst first; with -split_by also of
        // one path group, of one scenario or of both. Either `paths` or `pulses`.
        struct Section
        {
            const Scenario *scenario; // null: all of them
            std::size_t kind;
            std::string group; // empty: all of them
            std::vector<Reported> paths;
            std::vector<ReportedPulse> pulses;
            std::vector<FoundPulse> found; // what `pulses` are chosen from

            std::size_t size() const { return paths.size() + pulses.size(); }
        };

        // Section::kind of paths that nothing checks, after those in kind_names.
        constexpr std::size_t unconstrained_kind = kind_names.size();
        const char *kind_title(std::size_t kind) { return kind == unconstrained_kind ? "unconstrained" : kind_names[kind]; }

        double slack(const Reported &r) { return r.path.slack(); }
        double slack(const ReportedPulse &r) { return r.pulse.check.slack(); }
        double slack(const FoundPulse &r) { return r.check.slack(); }

        // Prints paths, in the report's units.
        class Printer
        {
        public:
            Printer(const Settings &settings, double time, std::string unit, double capacitance, double transition, bool many)
                : s_(settings), time_(time), unit_(std::move(unit)), capacitance_(capacitance), transition_(transition), many_(many)
            {
            }

            std::string full(const Reported &r, std::size_t index) const
            {
                const TimingPath &p = r.path;
                const PathNames &t = *r.names;
                const search::Check &c = p.check;
                const search::Tag tag = search::Arrivals::tag(c.launch);
                // What the data starts after: the launching clock's arrival, and the
                // delay outside an input or the time borrowed from the latch it starts at.
                const double launch = p.start == Fanin::Kind::start ? p.input_reference : p.launch_clock.empty() ? 0.0 : p.launch_clock.back().arrival;
                const double outside = p.start == Fanin::Kind::start ? p.input_external : p.borrowed;

                Table table(columns());
                table.section("Data path");
                Rows{*this, table, t, launch + outside}.walk(p.points, false);
                if (s_.clocks)
                {
                    const ClockWay start = clock_way(p.launch_clock, p.launch_origin), end = clock_way(p.capture_clock, p.capture_origin);
                    const std::size_t shared = start.shared(end);
                    print_clock(table, t, "Start clock path", start, shared);
                    print_clock(table, t, "End clock path", end, shared);
                }

                if (c.kind == CheckKind::unconstrained)
                {
                    std::vector<std::pair<double, std::string>> lines;
                    if (tag.clock >= 0 || some(launch))
                        lines.emplace_back(launch, "clock latency at start");
                    if (p.start == Fanin::Kind::start && (tag.clock >= 0 || some(outside)))
                        lines.emplace_back(outside, "input delay");
                    if (p.start == Fanin::Kind::borrow)
                        lines.emplace_back(outside, "time borrowed before the start");
                    lines.emplace_back(c.arrival - launch - outside, "data path");
                    lines.emplace_back(c.arrival, "arrival");
                    return block(index, table,
                                 {.start = t.name(p.points.front().vertex), .end = t.name(c.endpoint), .clocks = t.clock_edge(tag.clock, tag.edge) + " to none", .check = "none", .slack = p.slack(), .graph_slack = p.slack_before ? std::optional(-*p.slack_before) : std::nullopt, .scenario = r.scenario, .group = "", .arrival = c.arrival},
                                 amounts(lines));
                }
                return block(index, table,
                             {.start = t.name(p.points.front().vertex),
                              .end = t.name(c.endpoint),
                              .clocks = t.clock_edge(tag.clock, tag.edge) + " to " + t.clock_edge(c.clock, c.clock_edge),
                              .check = t.check_name(c) + (c.against == graph::none ? "" : " against " + t.name(c.against) + " " + edge_name(c.against_rf)),
                              .borrows = some(c.borrowed()) ? std::format("{} of at most {} {} from the next path", value(c.borrowed()), value(c.required - c.opens), unit_) : "",
                              .slack = p.slack(),
                              .graph_slack = p.slack_before,
                              .scenario = r.scenario,
                              .group = t.group(c.group)},
                             slack_lines(p, t, launch, outside));
            }

            // A clock's pulse, period or skew, in the same form: it has no data path.
            std::string full(const ReportedPulse &r, std::size_t index) const
            {
                const PulseCheck &c = r.pulse.check;
                const PathNames &t = *r.pulse.names;
                Table table(columns());
                if (s_.clocks)
                {
                    const search::PulseWays &ways = r.pulse.ways;
                    const ClockWay start = clock_way(ways.start, ways.start_origin), end = clock_way(ways.end, ways.end_origin);
                    const std::size_t shared = start.shared(end);
                    print_clock(table, t, "Start clock path", start, shared);
                    print_clock(table, t, "End clock path", end, shared);
                }
                return block(index, table,
                             {.start = r.pulse.start,
                              .end = r.pulse.end,
                              .clocks = t.clock_edge(c.clock, c.start.edge) + " to " + t.clock_edge(c.clock, c.end.edge),
                              .check = kind_names[kind_of(c)],
                              .slack = c.slack(),
                              .scenario = r.scenario,
                              .group = t.group(c.clock)},
                             slack_lines(r.pulse));
            }

            // One line per path; the first is number `index`.
            std::string list(const Section &section, std::size_t index) const
            {
                std::vector<Column> columns{{.title = "Path", .number = true}, {.title = section.kind == unconstrained_kind ? "Arrival" : "Slack", .number = true}, {.title = "Check"}, {.title = "Group"}};
                // Timed again on their own; clock checks aren't.
                const bool again = std::ranges::any_of(section.paths, [](const Reported &r) { return r.path.slack_before.has_value(); });
                if (again)
                    columns.insert(columns.begin() + 2, {.title = "Before", .number = true});
                if (many_)
                    columns.push_back({.title = "Scenario"});
                columns.push_back({.title = "Start"});
                columns.push_back({.title = "End"});
                Table table(columns);
                std::string title = kind_title(section.kind) + std::string(section.pulses.empty() ? " paths" : " checks");
                title[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(title[0])));
                if (s_.by_group)
                    title += " in group " + section.group;
                if (section.scenario)
                    title += " in scenario " + section.scenario->name;
                table.section(title);
                const auto row = [&](const std::string &scenario, double slack, std::string group, std::string start, std::string end, std::optional<double> before = {})
                {
                    std::vector<std::string> cells{std::to_string(index++), value(slack), kind_title(section.kind), std::move(group)};
                    if (again)
                        cells.insert(cells.begin() + 2, before ? value(*before) : "");
                    if (many_)
                        cells.push_back(scenario);
                    cells.push_back(std::move(start));
                    cells.push_back(std::move(end));
                    table.row(std::move(cells));
                };
                for (const Reported &r : section.paths)
                {
                    const TimingPath &p = r.path;
                    const PathNames &t = *r.names;
                    const bool checked = section.kind != unconstrained_kind;
                    row(r.scenario, checked ? p.slack() : p.check.arrival, checked ? t.group(p.check.group) : "none", t.name(p.points.front().vertex) + " " + edge_name(p.points.front().rf),
                        t.name(p.check.endpoint) + " " + edge_name(p.check.rf), p.slack_before && !checked ? -*p.slack_before : p.slack_before);
                }
                for (const ReportedPulse &r : section.pulses)
                {
                    const PulseCheck &c = r.pulse.check;
                    // A period is between edges at the clock's source.
                    const auto edge = [&](const PulseCheck::End &e) { return " " + std::string(edge_name(e.point < 0 ? e.edge : e.rf)); };
                    row(r.scenario, c.slack(), r.pulse.names->group(c.clock), r.pulse.start + edge(c.start), r.pulse.end + edge(c.end));
                }
                return table.text();
            }

            /// @brief The checks of a section; the first is number `index`.
            std::string print(const Section &section, std::size_t index) const
            {
                if (s_.list)
                    return list(section, index);
                std::string out;
                for (const Reported &r : section.paths)
                    out += full(r, index++);
                for (const ReportedPulse &r : section.pulses)
                    out += full(r, index++);
                return out;
            }

            /// @brief Each kind's worst, wherever it is in the report; nothing for one kind.
            std::string summary(std::span<const Section> sections) const
            {
                if (std::ranges::all_of(sections, [&](const Section &x) { return x.kind == sections.front().kind; }))
                    return "";
                Table table({{.title = "Worst slack", .number = true}, {.title = "Status"}, {.title = "Path", .number = true}, {.title = "Check"}});
                table.section("Summary");
                for (std::size_t kind = 0; kind <= unconstrained_kind; ++kind)
                {
                    std::optional<double> worst;
                    std::size_t index = 0, at = 0;
                    const auto add = [&](std::size_t of, double slack)
                    {
                        if (of == kind && (!worst || slack < *worst))
                        {
                            worst = slack;
                            at = index;
                        }
                        ++index;
                    };
                    for (const Section &section : sections)
                    {
                        for (const Reported &r : section.paths)
                            add(section.kind, slack(r));
                        for (const ReportedPulse &r : section.pulses)
                            add(section.kind, slack(r));
                    }
                    if (worst)
                        table.row({kind == unconstrained_kind ? "-" : value(*worst), kind == unconstrained_kind ? "not checked" : *worst < 0 ? "fail" : "pass", std::to_string(at), kind_title(kind)});
                }
                return table.text();
            }

        private:
            const Settings &s_;
            double time_;
            std::string unit_;
            double capacitance_, transition_;
            bool many_;

            // Shorter than any delay, whatever the digits.
            static bool some(double time) { return std::abs(time) > 1e-24; }
            std::string value(double time) const { return number(time / time_, s_.digits); }
            std::string ideal_latency(double time) const { return ", ideal latency " + value(time); }

            // What a check is, before its tables, and the amounts of its slack after them.
            struct Head
            {
                std::string start, end, clocks, check, borrows = {};
                double slack;
                // Of a path timed again on its own.
                std::optional<double> graph_slack = {};
                std::string scenario, group;
                // Instead of the slack, where nothing is checked.
                std::optional<double> arrival = {};
            };
            std::string block(std::size_t index, const Table &table, const Head &head, const std::string &amounts) const
            {
                const std::string rule = table.rule();
                std::string out = std::format("Path {}\n{}", index, rule);
                const auto field = [&](const char *name, const std::string &value) { out += std::format("{:<9} {}\n", name, value); };
                field("Start:", head.start);
                field("End:", head.end);
                field("Clocks:", head.clocks);
                field("Check:", head.check);
                if (!head.borrows.empty())
                    field("Borrows:", head.borrows);
                field(head.arrival ? "Arrival:" : "Slack:", value(head.arrival.value_or(head.slack)) + " " + unit_ +
                                                              (head.graph_slack ? std::format(", with its own transitions; {} with the worst at each pin", value(*head.graph_slack)) : ""));
                field("Scenario:", head.scenario);
                if (head.arrival)
                {
                    field("Status:", "not checked");
                    return out + rule + "\n" + table.text() + "Arrival\n" + rule + amounts + rule + "\n";
                }
                field("Group:", head.group);
                const bool hidden = head.slack < 0 && value(head.slack).find_first_not_of("0.") == std::string::npos;
                field("Status:", head.slack >= 0 ? "pass" : hidden ? "fail, by less than the digits shown" : "fail");
                return out + rule + "\n" + table.text() + "Slack\n" + rule + amounts + rule + "\n";
            }

            std::vector<Column> columns() const
            {
                std::vector<Column> out;
                const auto numbers = [&](const char *title) { out.push_back({.title = title, .number = true, .min_width = 6}); };
                numbers("Cell");
                numbers("Wire");
                if (s_.derate)
                    numbers("Derate");
                if (s_.sigma)
                    numbers("Sigma");
                if (s_.crosstalk)
                    numbers("Crosstalk");
                if (s_.slew)
                    numbers("Slew");
                if (s_.load)
                    numbers("Load");
                numbers("Fanout");
                numbers("Total");
                out.push_back({.title = "Properties", .min_width = 20});
                out.push_back({.title = "Reference"});
                out.push_back({.title = s_.split_nets ? "Pin/Net" : "Pin"});
                return out;
            }

            struct Row
            {
                std::optional<double> cell, wire, derate, sigma, crosstalk, slew, load; // sigma: the cell delay's, with its wire's
                std::optional<std::uint32_t> fanout;
                double total;
                std::string properties, reference, name;
            };
            void add(Table &table, const Row &r) const
            {
                const auto shown = [&](const std::optional<double> &x) { return x ? value(*x) : std::string(); };
                std::vector<std::string> cells{shown(r.cell), shown(r.wire)};
                if (s_.derate)
                    cells.push_back(r.derate ? number(*r.derate, s_.digits) : "");
                if (s_.sigma)
                    cells.push_back(shown(r.sigma));
                if (s_.crosstalk)
                    cells.push_back(shown(r.crosstalk));
                if (s_.slew)
                    cells.push_back(r.slew ? value(*r.slew * transition_) : "");
                if (s_.load)
                    cells.push_back(r.load ? number(*r.load / capacitance_, s_.digits) : "");
                cells.push_back(r.fanout ? std::to_string(*r.fanout) : "");
                cells.push_back(value(r.total));
                cells.insert(cells.end(), {r.properties, r.reference, r.name});
                table.row(std::move(cells));
            }

            // The rows of pins one after another: one for each cell, with the wire
            // before it, and one for the pin at the end. With -split_nets each wire has
            // its own.
            struct Rows
            {
                const Printer &printer;
                Table &table;
                const PathNames &t;
                double zero; // the arrival that Total starts from
                std::size_t shared = 0; // cells up to this point are in both clock paths

                // Of the net that the row's last pin drives.
                std::optional<double> load(const PathPoint &p) const { return t.drives(p.vertex) ? std::optional(p.capacitance) : std::nullopt; }
                // The same net's, for the row of points[i]: with -split_nets only if the
                // net has no row, as after an ideal clock's source. It can be 0
                // (set_port_fanout_number).
                std::optional<std::uint32_t> fanout(const std::vector<PathPoint> &points, std::size_t i) const
                {
                    const bool net_row = printer.s_.split_nets && i + 1 < points.size() && !t.through_cell(points[i + 1]);
                    return t.drives(points[i].vertex) && !net_row ? std::optional(points[i].fanout) : std::nullopt;
                }

                // A wire's, which only the transition into it gives it.
                static std::optional<double> own_sigma(const PathPoint &p) { return p.incr_spread.variance > 0 ? std::optional(std::sqrt(p.incr_spread.variance)) : std::nullopt; }

                void pin(const PathPoint &p, std::optional<std::uint32_t> fanout, std::optional<double> cell, std::optional<double> wire, const std::string &more = {}) const
                {
                    printer.add(table, {.cell = cell, .wire = wire, .sigma = cell ? std::optional(std::sqrt(p.spread.variance)) : wire ? own_sigma(p) : std::nullopt, .crosstalk = wire ? std::optional(p.crosstalk) : std::nullopt, .slew = p.slew,
                                        .load = load(p), .fanout = fanout, .total = p.arrival - zero,
                                        .properties = std::string(edge_name(p.rf)) + more, .reference = t.reference(p.vertex), .name = t.name(p.vertex)});
                }

                void walk(const std::vector<PathPoint> &points, bool first_printed) const
                {
                    const bool split = printer.s_.split_nets;
                    // The wire to the pin before, for that pin's cell's row, and its crosstalk.
                    std::optional<double> wire, crosstalk;
                    double wire_variance = 0; // with statistical_transitions
                    bool wire_overridden = false;
                    const auto overridden = [](bool is) { return is ? ", override" : ""; };
                    for (std::size_t i = 0; i < points.size(); ++i)
                    {
                        const PathPoint &p = points[i];
                        const bool enters = i + 1 < points.size() && t.through_cell(points[i + 1]);
                        if (i == 0)
                        {
                            // Before it only a port's drive counts.
                            const double drive = p.arrival - zero;
                            if (first_printed)
                                continue;
                            if (!enters || some(drive))
                                pin(p, fanout(points, i), some(drive) ? std::optional(drive) : std::nullopt, std::nullopt);
                            else if (!split)
                                wire = crosstalk = 0;
                        }
                        else if (t.through_cell(p))
                        {
                            printer.add(table, {.cell = p.incr, .wire = wire, .derate = p.derate, .sigma = std::sqrt(p.incr_spread.variance + wire_variance), .crosstalk = crosstalk, .slew = p.slew, .load = load(p),
                                                .fanout = fanout(points, i), .total = p.arrival - zero,
                                                .properties = std::string(edge_name(p.rf)) + (i < shared ? ", shared" : "") + overridden(p.overridden || wire_overridden), .reference = t.reference(p.vertex),
                                                .name = t.arc(points[i - 1].vertex, p.vertex)});
                            wire.reset();
                            crosstalk.reset();
                            wire_variance = 0;
                            wire_overridden = false;
                        }
                        else
                        {
                            const bool ideal = some(p.network_latency);
                            const double delay = p.incr - p.network_latency;
                            if (split)
                                printer.add(table, {.wire = delay, .derate = p.derate, .sigma = own_sigma(p), .crosstalk = p.crosstalk, .slew = p.slew,
                                                    .fanout = points[i - 1].fanout, .total = p.arrival - p.network_latency - zero,
                                                    .properties = std::string(edge_name(p.rf)) + (p.rc ? ", RC" : "") + overridden(p.overridden),
                                                    .name = t.net(points[i - 1].vertex)});
                            if (!enters || ideal)
                                pin(p, fanout(points, i), std::nullopt, split ? std::nullopt : std::optional(delay), (ideal ? printer.ideal_latency(p.network_latency) : "") + overridden(!split && p.overridden));
                            else if (!split)
                            {
                                wire = delay;
                                crosstalk = p.crosstalk;
                                wire_variance = p.incr_spread.variance;
                                wire_overridden = p.overridden;
                            }
                        }
                    }
                }
            };

            // What is shown of a clock's way to a pin.
            struct ClockWay
            {
                double latency = 0; // of the source it starts at
                std::vector<PathPoint> points;
                // An ideal network: the pin, after its latency.
                std::optional<PathPoint> ideal;

                // How many pins it starts with that `other` starts with too.
                std::size_t shared(const ClockWay &other) const
                {
                    std::size_t n = 0;
                    while (n < points.size() && n < other.points.size() && points[n].vertex == other.points[n].vertex)
                        ++n;
                    return n;
                }
            };
            ClockWay clock_way(const std::vector<PathPoint> &way, const search::ClockOrigin &o) const
            {
                ClockWay out;
                if (way.empty())
                    return out;
                const bool master = s_.master_clocks && !o.master.empty();
                out.latency = master ? o.master_latency : o.latency;
                out.points = master ? o.master : std::vector{way.front()};
                if (o.propagated)
                    out.points.insert(out.points.end(), way.begin() + 1, way.end());
                else
                {
                    const double before = master ? o.master.back().arrival : o.latency;
                    if (!master)
                        out.points.front().arrival = before;
                    if (way.size() > 1 || some(way.back().arrival - before))
                    {
                        out.ideal = way.back();
                        out.ideal->incr = way.back().arrival - before;
                    }
                }
                return out;
            }
            void print_clock(Table &table, const PathNames &t, const char *title, const ClockWay &way, std::size_t shared) const
            {
                // An input's or output's clock has no way to a pin.
                if (way.points.empty())
                    return;
                table.section(title);
                const Rows rows{*this, table, t, 0, shared};
                PathPoint source = way.points.front();
                const double drive = source.arrival - source.network_latency - way.latency;
                const std::optional<std::uint32_t> fanout = rows.fanout(way.points, 0);
                source.arrival = way.latency;
                add(table, {.slew = source.slew, .load = rows.load(source), .fanout = fanout, .total = way.latency,
                            .properties = std::string(edge_name(source.rf)) + ", source latency", .reference = t.reference(source.vertex), .name = t.name(source.vertex)});
                if (some(drive))
                {
                    source.arrival += drive;
                    rows.pin(source, fanout, drive, std::nullopt, ", port drive");
                }
                if (some(source.network_latency))
                    rows.pin(way.points.front(), fanout, std::nullopt, std::nullopt, ideal_latency(source.network_latency));
                rows.walk(way.points, true);
                if (way.ideal)
                    rows.pin(*way.ideal, rows.fanout({*way.ideal}, 0), std::nullopt, std::nullopt, ideal_latency(way.ideal->incr));
            }

            // The time between the two clock edges.
            std::string relation_name(const search::Check &c, const search::Tag &launch, const PathNames &t) const
            {
                if (c.delay)
                    return c.mm == late ? "maximum delay" : "minimum delay";
                if (launch.clock == c.clock && launch.edge == c.clock_edge && c.clock >= 0)
                {
                    const std::string clock = t.clock(c.clock);
                    const double periods = c.relation / t.period(c.clock), whole = std::round(periods);
                    if (std::abs(periods - whole) < 1e-6)
                        return whole == 0             ? "same edge of " + clock
                               : std::abs(whole) == 1 ? "one period of " + clock
                                                      : std::format("{:.0f} periods of {}", std::abs(whole), clock);
                }
                return std::format("{} at {} to {} at {}", t.clock_edge(launch.clock, launch.edge), value(c.launch_edge), t.clock_edge(c.clock, c.clock_edge),
                                   value(c.launch_edge + c.relation));
            }

            // Amounts that add up to the slack.
            std::string slack_lines(const TimingPath &p, const PathNames &t, double launch, double outside) const
            {
                const search::Check &c = p.check;
                const search::Tag tag = search::Arrivals::tag(c.launch);
                // What gives a late arrival time takes it from an early one.
                const double sign = c.mm == late ? 1 : -1;
                std::vector<std::pair<double, std::string>> lines;
                lines.emplace_back(sign * c.relation, relation_name(c, tag, t));
                lines.emplace_back(-sign * (c.arrival - launch - outside), "data path");
                if (p.start == Fanin::Kind::start && (tag.clock >= 0 || some(outside)))
                    lines.emplace_back(-sign * outside, "input delay");
                if (p.start == Fanin::Kind::borrow)
                    lines.emplace_back(-sign * outside, "time borrowed before the start");
                if (((tag.clock >= 0 || c.clock >= 0) && !c.no_latency) || some(launch) || some(c.clock_arrival))
                    lines.emplace_back(sign * (c.clock_arrival - launch),
                                       c.against == graph::none ? std::format("clock skew: {} at end, {} at start", value(c.clock_arrival), value(launch))
                                                                : std::format("{} at {} {}, less the clock's {} at start", value(c.clock_arrival), t.name(c.against), edge_name(c.against_rf), value(launch)));
                if (some(c.credit))
                    lines.emplace_back(c.credit, "credit for the shared clock path");
                if (some(c.uncertainty))
                    lines.emplace_back(-c.uncertainty, "clock uncertainty");
                if (c.kind != CheckKind::output)
                    lines.emplace_back(-c.value, t.check_name(c) + " time of end" +
                                                     (s_.derate && c.check != graph::none ? ", derate " + number(c.derate, s_.digits) : "") +
                                                     (t.overridden(c) ? ", override" : ""));
                else if (c.clock >= 0 || some(c.value))
                    lines.emplace_back(-sign * c.value, "output delay");
                if (some(c.limited))
                    lines.emplace_back(-c.limited, "borrowing limit of " + value(c.borrow_limit));
                if (c.sigmas != 0)
                {
                    const double even = c.sigmas * std::sqrt(c.variance());
                    lines.emplace_back(-even, std::format("{:g} standard deviation{} of {}{}", c.sigmas, c.sigmas == 1 ? "" : "s", value(std::sqrt(c.variance())),
                                                          c.shared_spread.variance > 0 ? ", without the shared clock path's" : ""));
                    if (some(c.margin() - even))
                        lines.emplace_back(even - c.margin(), "skewness of the variation");
                }
                lines.emplace_back(p.slack(), "slack");
                return amounts(lines);
            }
            std::string slack_lines(const NamedPulse &pulse) const
            {
                const PulseCheck &c = pulse.check;
                const PathNames &t = *pulse.names;
                const std::string clock = t.clock(c.clock);
                const bool skew = c.kind == PulseKind::skew;
                std::string from = "from the library";
                switch (c.source)
                {
                case PulseSource::library:
                    break;
                case PulseSource::design:
                    from = "set on the design";
                    break;
                case PulseSource::clock:
                    from = "set on clock " + clock;
                    break;
                case PulseSource::cell:
                    from = "set on cell " + pulse.limit_cell;
                    break;
                case PulseSource::pin:
                    from = "set on the pin";
                    break;
                }
                std::vector<std::pair<double, std::string>> lines;
                if (skew)
                    lines.emplace_back(c.limit, "largest skew, " + from);
                if (!skew || some(c.ideal))
                    lines.emplace_back(c.sign() * c.ideal, c.start.edge != c.end.edge                  ? t.clock_edge(c.clock, c.start.edge) + " to " + t.clock_edge(c.clock, c.end.edge)
                                                           : !some(c.ideal)                            ? "same edge of " + clock
                                                           : std::abs(c.ideal / t.period(c.clock) - 1) < 1e-6 ? "one period of " + clock
                                                                                                       : t.clock_edge(c.clock, c.start.edge) + " to the next one");
                if (c.kind != PulseKind::period)
                    lines.emplace_back(c.sign() * (c.closes - c.opens), std::format("clock latency: {} at end, {} at start", value(c.closes), value(c.opens)));
                if (some(c.credit))
                    lines.emplace_back(c.credit, "credit for the shared clock path");
                if (some(c.jitter))
                    lines.emplace_back(-c.jitter, "clock jitter");
                if (some(c.variation))
                    lines.emplace_back(-c.variation, "variation of the clock latencies");
                if (!skew)
                    lines.emplace_back(-c.limit, std::format("{}{}, {}", c.kind == PulseKind::period ? "" : "minimum ", kind_names[kind_of(c)], from));
                lines.emplace_back(c.slack(), "slack");
                return amounts(lines);
            }
            std::string amounts(const std::vector<std::pair<double, std::string>> &lines) const
            {
                std::size_t width = 8;
                for (const auto &[amount, name] : lines)
                    width = std::max(width, value(amount).size() + 2);
                std::string out;
                for (const auto &[amount, name] : lines)
                    out += std::format("{:>{}}   {}\n", value(amount), width, name);
                return out;
            }
        };
    }

    namespace
    {
        // That some clock pins weren't checked; nothing for none.
        std::string skipped(std::ptrdiff_t pins)
        {
            return pins ? std::format("Not checked: {} clock pin{} whose pulse, period or skew isn't known (sta_clock_pulses).\n\n", pins, pins == 1 ? "" : "s") : "";
        }

        // The paths of -stored, as they are stored: no timing is worked out.
        Result<std::string> stored_report(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const sdc::ParsedArgs &parsed,
                                          const std::string &date)
        {
            const le::Root &root = view.root();
            std::vector<le::StaPathId> ids;
            std::vector<le::StaClockCheckId> checks;
            int unchecked = 0; // clock pins, of the snapshots given whole
            for (const std::string &word : parsed.list("-stored"))
            {
                if (const auto id = view.resolve_token<le::StaPathId>(word))
                    ids.push_back(*id);
                else if (const auto check = view.resolve_token<le::StaClockCheckId>(word))
                    checks.push_back(*check);
                else if (const auto snapshot = view.resolve_token<le::StaSnapshotId>(word))
                {
                    std::ranges::copy(root.get_sta_snapshot_paths(*snapshot), std::back_inserter(ids));
                    std::ranges::copy(root.get_sta_snapshot_clock_checks(*snapshot), std::back_inserter(checks));
                    unchecked = std::max(unchecked, root.get_sta_snapshot(*snapshot)->unchecked_clock_pins);
                }
                else
                    return fail("STA-RPT-003", std::format("-stored: {} isn't a snapshot (sta_run), nor a path or clock check of one ([get_sta_paths], [get_sta_clock_checks])", word));
            }

            // Units as the scenario's mode has them; the session's when that is gone.
            const le::StaScenarioData *first = !ids.empty()      ? root.get_sta_scenario(root.get_sta_path(ids.front())->scenario)
                                               : !checks.empty() ? root.get_sta_scenario(root.get_sta_clock_check(checks.front())->scenario)
                                                                 : nullptr;
            const le::StaModeData *mode = first ? root.get_sta_mode(first->mode) : nullptr;
            util::UserUnits units;
            for (const Quantity q : {Quantity::time, Quantity::capacitance})
                units.set_scale(q, model::shown_unit(q, mode ? *mode : le::StaModeData{}, view.user_units()));
            const double time = units.scale(Quantity::time);
            const auto s = settings(parsed, model::options(root), time);
            if (!s)
                return std::unexpected(s.error());

            // Kind by kind, else in the order given.
            std::vector<Section> sections;
            for (std::size_t kind = 0; kind < kind_names.size(); ++kind)
                sections.push_back({.scenario = nullptr, .kind = kind});
            std::vector<std::string> scenarios, designs;
            std::vector<le::StaSnapshotId> snapshots;
            const auto add = [](auto &all, const auto &x)
            {
                if (std::ranges::find(all, x) == all.end())
                    all.push_back(x);
            };
            // Its scenario's name.
            const auto add_from = [&](const auto &data)
            {
                const le::StaScenarioData *scenario = root.get_sta_scenario(data.scenario);
                add(snapshots, data.snapshot);
                add(scenarios, scenario ? scenario->name : "(deleted)");
                return scenario ? scenario->name : "(deleted)";
            };
            for (const le::StaPathId id : ids)
            {
                results::StoredPath stored = results::from_objects(root, id);
                Reported r{add_from(*root.get_sta_path(id)), std::move(stored.names), std::move(stored.path)};
                sections[r.names->kind(r.path.check)].paths.push_back(std::move(r));
            }
            for (const le::StaClockCheckId id : checks)
            {
                ReportedPulse r{add_from(*root.get_sta_clock_check(id)), results::from_objects(root, id)};
                sections[kind_of(r.pulse.check)].pulses.push_back(std::move(r));
            }
            std::erase_if(sections, [](const Section &x) { return !x.size(); });
            std::string made;
            for (const le::StaSnapshotId id : snapshots)
            {
                const le::StaSnapshotData &snapshot = *root.get_sta_snapshot(id);
                const le::DesignData *design = root.get_design(snapshot.design);
                add(designs, design ? design->name : "(deleted)");
                made += std::format("Stored as {} by {}{}\n", snapshot.name, snapshot.command,
                                    results::stale(engine, view, snapshot) ? "; the design or its constraints changed since" : "");
            }

            // How many instead of which: their numbers say nothing.
            std::vector<std::string> shown(args.begin(), args.end());
            for (std::size_t i = 0; i + 1 < shown.size(); ++i)
                if (shown[i].size() > 2 && std::string_view("-stored").starts_with(shown[i]))
                    shown[i + 1] = std::format("{} path{}", ids.size() + checks.size(), ids.size() + checks.size() == 1 ? "" : "s");
            std::string out = header("sta_paths", shown, joined(designs), scenarios,
                                     std::format("times in {}, loads in {}", units.name(Quantity::time), units.name(Quantity::capacitance)), date) +
                              made + "\n";
            const std::string not_checked = skipped(unchecked);
            if (sections.empty())
                return out + not_checked + "No path found.\n";
            const Printer printer(*s, time, units.name(Quantity::time), units.scale(Quantity::capacitance), 1, scenarios.size() > 1);
            out += printer.summary(sections) + not_checked;
            std::size_t index = 0;
            for (const Section &section : sections)
            {
                out += printer.print(section, index);
                index += section.size();
            }
            return out;
        }
    }

    bool stored_paths_asked(std::span<const std::string> args)
    {
        const auto parsed = parse(spec(), "sta_paths", args);
        return parsed && parsed->has("-stored");
    }

    Result<std::string> report_paths(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_paths", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        if (parsed->has("-stored"))
            return stored_report(engine, view, args, *parsed, date);
        const auto ids = report::scenarios(root, *parsed);
        if (!ids)
            return std::unexpected(ids.error());

        const le::StaAnalysisData options = model::options(root);
        const le::StaModeData &mode = *root.get_sta_mode(root.get_sta_scenario(ids->front())->mode);
        const double time = model::shown_unit(Quantity::time, mode, view.user_units()),
                     capacitance = model::shown_unit(Quantity::capacitance, mode, view.user_units());
        const auto s = settings(*parsed, options, time);
        if (!s)
            return std::unexpected(s.error());

        const auto netlist = engine.netlist(view);
        if (!netlist)
            return std::unexpected(netlist.error());
        const auto selection = PathSelection::of(view, **netlist, *ids, *parsed);
        if (!selection)
            return std::unexpected(selection.error());

        std::vector<Scenario> scenarios;
        std::vector<std::string> names;
        std::vector<std::shared_ptr<const search::Slacks>> timing;
        for (const le::StaScenarioId id : *ids)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(id);
            auto slacks = engine.slacks(view, id);
            if (!slacks)
                return fail(slacks.error().id, std::format("scenario {}: {}", data.name, slacks.error().text));
            timing.push_back(*slacks);
            names.push_back(data.name);
            scenarios.push_back({id, data.name, data.mode, data.setup, data.hold, std::move(*slacks)});
        }
        if (const auto known = selection->check_groups(timing); !known)
            return std::unexpected(known.error());

        // The worst of each scenario and group, then the worst of those in each
        // list the report has: the limits count per list.
        std::vector<Section> sections;
        const auto section_of = [&](const Scenario &scenario, std::size_t kind, int group) -> Section &
        {
            const Scenario *own = s->by_scenario ? &scenario : nullptr;
            const std::string name = s->by_group ? scenario.slacks->group_name(group) : std::string();
            const auto at = std::ranges::find_if(sections, [&](const Section &x) { return x.scenario == own && x.kind == kind && x.group == name; });
            return at != sections.end() ? *at : sections.emplace_back(own, kind, name);
        };
        std::vector<std::uint8_t> unchecked;
        for (const Scenario &scenario : scenarios)
        {
            const search::Slacks &slacks = *scenario.slacks;
            search::PathQuery q{.setup = s->setup && scenario.setup,
                                .hold = s->hold && scenario.hold,
                                .by_class = true,
                                .max_paths = s->count,
                                .nworst = s->per_endpoint,
                                .unique_pins = s->distinct_routes,
                                .slack_lesser_than = s->below,
                                .slack_greater_than = s->above};
            if (const auto set = set_recalc(q, s->recalc, options, engine, view, scenario.id); !set)
                return std::unexpected(set.error());
            if (!selection->narrow(q, slacks, scenario.mode))
                continue;
            const auto names_here = std::make_shared<const LiveNames>(slacks);
            for (TimingPath &p : search::find_paths(slacks, q, &engine.executor(), &engine.messages()))
            {
                Section &section = section_of(scenario, names_here->kind(p.check), p.check.group);
                section.paths.push_back({scenario.name, names_here, std::move(p)});
            }
            if (s->unconstrained)
            {
                q.unconstrained = true;
                q.by_class = false;
                for (TimingPath &p : search::find_paths(slacks, q, &engine.executor(), &engine.messages()))
                {
                    Section &section = section_of(scenario, unconstrained_kind, p.check.group);
                    section.paths.push_back({scenario.name, names_here, std::move(p)});
                }
            }
            if (!s->pulses)
                continue;
            search::PulseChecks checks = search::check_pulses(root, slacks, s->pulses, !s->below || *s->below > 0, &engine.executor(), &engine.messages());
            unchecked.resize(checks.unchecked.size(), 0);
            for (std::size_t pin = 0; pin < unchecked.size(); ++pin)
                unchecked[pin] |= checks.unchecked[pin];
            const graph::TimingGraph &graph = slacks.arrivals().graph();
            // Groups come up in the order of their paths'.
            if (s->by_group)
                std::ranges::stable_sort(checks.checks, {}, &PulseCheck::clock);
            for (const PulseCheck &c : checks.checks)
            {
                if (search::takes(q, graph, c))
                    section_of(scenario, kind_of(c), c.clock).found.push_back({&scenario, names_here, c});
            }
        }
        // Scenario by scenario if asked; kind by kind; groups in the order they came up.
        std::ranges::stable_sort(sections, [](const Section &a, const Section &b)
                                 { return a.scenario == b.scenario ? a.kind < b.kind : std::less<>()(a.scenario, b.scenario); });
        const auto worse = [](const auto &a, const auto &b) { return slack(a) < slack(b); };
        for (Section &section : sections)
        {
            std::ranges::stable_sort(section.paths, worse);
            std::map<VertexId, std::size_t> per_endpoint;
            std::set<std::vector<VertexId>> pins;
            std::vector<Reported> kept;
            for (Reported &r : section.paths)
            {
                if (kept.size() == s->count)
                    break;
                std::vector<VertexId> way;
                for (const PathPoint &x : r.path.points)
                    way.push_back(x.vertex);
                if (per_endpoint[r.path.check.endpoint] == s->per_endpoint || (s->distinct_routes && !pins.insert(std::move(way)).second))
                    continue;
                ++per_endpoint[r.path.check.endpoint];
                kept.push_back(std::move(r));
            }
            section.paths = std::move(kept);

            std::ranges::stable_sort(section.found, worse);
            std::map<Index, std::size_t> per_pin;
            for (const FoundPulse &r : section.found)
            {
                if (section.pulses.size() == s->count)
                    break;
                if (std::size_t &n = per_pin[r.check.pin]; n < s->per_endpoint)
                {
                    ++n;
                    section.pulses.push_back({r.scenario->name, named(*r.scenario->slacks, r.names, r.check, s->clocks)});
                }
            }
            section.found.clear();
        }
        util::UserUnits units;
        units.set_scale(Quantity::time, time);
        units.set_scale(Quantity::capacitance, capacitance);
        std::string out = header("sta_paths", args, (*netlist)->top_name(), names,
                                 std::format("times in {}, loads in {}", units.name(Quantity::time), units.name(Quantity::capacitance)), date) + "\n";
        // The whole design's, so not where only some of it is asked for.
        const std::string not_checked = skipped(!parsed->all_of({"-in_group", "-to", "-rise_to", "-fall_to"}).empty() ? 0 : std::ranges::count(unchecked, std::uint8_t{1}));
        if (sections.empty())
            return out + not_checked + "No path found.\n";
        const Printer printer(*s, time, units.name(Quantity::time), capacitance, (options.transition_upper_pct - options.transition_lower_pct) / 100, scenarios.size() > 1);
        out += printer.summary(sections) + not_checked;
        // A scenario with nothing to show says so in its place.
        auto next = scenarios.begin();
        const auto empty_until = [&](const Scenario *scenario)
        {
            for (; s->by_scenario && next != scenarios.end() && &*next != scenario; ++next)
                if (std::ranges::none_of(sections, [&](const Section &x) { return x.scenario == &*next; }))
                    out += std::format("No path found in scenario {}.\n\n", next->name);
        };
        // Numbered through the whole report.
        std::size_t index = 0;
        for (const Section &section : sections)
        {
            empty_until(section.scenario);
            out += printer.print(section, index);
            index += section.size();
        }
        empty_until(nullptr);
        return out;
    }
}
