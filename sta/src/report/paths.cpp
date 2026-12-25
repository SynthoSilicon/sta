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
#include <cmath>
#include <format>
#include <functional>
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
            bool setup = true, hold = false;
            std::size_t count = 1, per_endpoint = 1;
            bool distinct_routes = false;
            // The lists the paths are in, besides one per check.
            bool by_group = false, by_scenario = false;
            int digits = 3;
            bool list = false;
            bool clocks = false, master_clocks = false;
            bool split_nets = false, slew = false, load = false, derate = false, crosstalk = false;
            std::optional<double> below, above;
        };

        Result<Settings> settings(const sdc::ParsedArgs &args, const le::StaAnalysisData &options, double time)
        {
            Settings out;
            const auto check = checks(args, {.setup = true, .hold = false});
            if (!check)
                return std::unexpected(check.error());
            out.setup = check->setup;
            out.hold = check->hold;
            const auto split = chosen(args, "-split_by", std::array{"group", "scenario"});
            if (!split)
                return std::unexpected(split.error());
            out.by_group = (*split)[0];
            out.by_scenario = (*split)[1];
            const auto columns = chosen(args, "-columns", std::array{"slew", "load", "derate", "crosstalk"});
            if (!columns)
                return std::unexpected(columns.error());
            out.slew = (*columns)[0];
            out.load = (*columns)[1];
            out.derate = (*columns)[2];
            out.crosstalk = (*columns)[3];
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
        // Paths printed together, worst first: of setup or hold; with -split_by
        // also of one path group, of one scenario or of both.
        struct Section
        {
            const Scenario *scenario; // null: all of them
            int mm;
            std::string group; // empty: all of them
            std::vector<Reported> paths;
        };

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

                const std::string rule = table.rule();
                std::string out = std::format("Path {}\n{}", index, rule);
                const auto field = [&](const char *name, const std::string &value) { out += std::format("{:<9} {}\n", name, value); };
                field("Start:", t.name(p.points.front().vertex));
                field("End:", t.name(c.endpoint));
                field("Clocks:", t.clock_edge(tag.clock, tag.edge) + " to " + t.clock_edge(c.clock, c.clock_edge));
                field("Check:", t.check_name(c) + (c.against == graph::none ? "" : " against " + t.name(c.against) + " " + edge_name(c.against_rf)));
                if (some(c.borrowed()))
                    field("Borrows:", std::format("{} of at most {} {} from the next path", value(c.borrowed()), value(c.required - c.opens), unit_));
                field("Slack:", value(p.slack()) + " " + unit_);
                field("Scenario:", r.scenario);
                field("Group:", t.group(c.group));
                const bool hidden = p.slack() < 0 && value(p.slack()).find_first_not_of("0.") == std::string::npos;
                field("Status:", p.slack() >= 0 ? "pass" : hidden ? "fail, by less than the digits shown" : "fail");
                out += rule + "\n" + table.text();
                return out + "Slack\n" + rule + slack_lines(p, t, launch, outside) + rule + "\n";
            }

            /// @brief Each section, with its paths numbered through them all.
            std::string all(std::span<const Section> sections) const
            {
                std::string out;
                std::size_t index = 0;
                for (const Section &section : sections)
                {
                    out += print(section, index);
                    index += section.paths.size();
                }
                return out;
            }
            /// @brief The first path is number `index`.
            std::string print(const Section &section, std::size_t index) const
            {
                if (s_.list)
                    return list(section, index);
                std::string out;
                for (const Reported &r : section.paths)
                    out += full(r, index++);
                return out;
            }

        private:
            // One line per path; the first is number `index`.
            std::string list(const Section &section, std::size_t index) const
            {
                std::vector<Column> columns{{.title = "Path", .number = true}, {.title = "Slack", .number = true}, {.title = "Check"}, {.title = "Group"}};
                if (many_)
                    columns.push_back({.title = "Scenario"});
                columns.push_back({.title = "Start"});
                columns.push_back({.title = "End"});
                Table table(columns);
                std::string title = section.mm == late ? "Setup paths" : "Hold paths";
                if (s_.by_group)
                    title += " in group " + section.group;
                if (section.scenario)
                    title += " in scenario " + section.scenario->name;
                table.section(title);
                for (const Reported &r : section.paths)
                {
                    const TimingPath &p = r.path;
                    const PathNames &t = *r.names;
                    std::vector<std::string> cells{std::to_string(index++), value(p.slack()), t.check_name(p.check), t.group(p.check.group)};
                    if (many_)
                        cells.push_back(r.scenario);
                    cells.push_back(t.name(p.points.front().vertex) + " " + edge_name(p.points.front().rf));
                    cells.push_back(t.name(p.check.endpoint) + " " + edge_name(p.check.rf));
                    table.row(std::move(cells));
                }
                return table.text();
            }

            const Settings &s_;
            double time_;
            std::string unit_;
            double capacitance_, transition_;
            bool many_;

            // Shorter than any delay, whatever the digits.
            static bool some(double time) { return std::abs(time) > 1e-24; }
            std::string value(double time) const { return number(time / time_, s_.digits); }
            std::string ideal_latency(double time) const { return ", ideal latency " + value(time); }

            std::vector<Column> columns() const
            {
                std::vector<Column> out;
                const auto numbers = [&](const char *title) { out.push_back({.title = title, .number = true, .min_width = 6}); };
                numbers("Cell");
                numbers("Wire");
                if (s_.derate)
                    numbers("Derate");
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
                std::optional<double> cell, wire, derate, crosstalk, slew, load;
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

                void pin(const PathPoint &p, std::optional<std::uint32_t> fanout, std::optional<double> cell, std::optional<double> wire, const std::string &more = {}) const
                {
                    printer.add(table, {.cell = cell, .wire = wire, .crosstalk = wire ? std::optional(p.crosstalk) : std::nullopt, .slew = p.slew,
                                        .load = load(p), .fanout = fanout, .total = p.arrival - zero,
                                        .properties = std::string(edge_name(p.rf)) + more, .reference = t.reference(p.vertex), .name = t.name(p.vertex)});
                }

                void walk(const std::vector<PathPoint> &points, bool first_printed) const
                {
                    const bool split = printer.s_.split_nets;
                    // The wire to the pin before, for that pin's cell's row, and its crosstalk.
                    std::optional<double> wire, crosstalk;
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
                            printer.add(table, {.cell = p.incr, .wire = wire, .derate = p.derate, .crosstalk = crosstalk, .slew = p.slew, .load = load(p),
                                                .fanout = fanout(points, i), .total = p.arrival - zero,
                                                .properties = std::string(edge_name(p.rf)) + (i < shared ? ", shared" : ""), .reference = t.reference(p.vertex),
                                                .name = t.arc(points[i - 1].vertex, p.vertex)});
                            wire.reset();
                            crosstalk.reset();
                        }
                        else
                        {
                            const bool ideal = some(p.network_latency);
                            const double delay = p.incr - p.network_latency;
                            if (split)
                                printer.add(table, {.wire = delay, .derate = p.derate, .crosstalk = p.crosstalk, .slew = p.slew,
                                                    .fanout = points[i - 1].fanout, .total = p.arrival - p.network_latency - zero,
                                                    .properties = std::string(edge_name(p.rf)) + (p.rc ? ", RC" : ""),
                                                    .name = t.net(points[i - 1].vertex)});
                            if (!enters || ideal)
                                pin(p, fanout(points, i), std::nullopt, split ? std::nullopt : std::optional(delay), ideal ? printer.ideal_latency(p.network_latency) : "");
                            else if (!split)
                            {
                                wire = delay;
                                crosstalk = p.crosstalk;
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
                                                     (s_.derate && c.check != graph::none ? ", derate " + number(c.derate, s_.digits) : ""));
                else if (c.clock >= 0 || some(c.value))
                    lines.emplace_back(-sign * c.value, "output delay");
                if (some(c.limited))
                    lines.emplace_back(-c.limited, "borrowing limit of " + value(c.borrow_limit));
                lines.emplace_back(p.slack(), "slack");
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
        // The paths of -stored, as they are stored: no timing is worked out.
        Result<std::string> stored_report(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const sdc::ParsedArgs &parsed,
                                          const std::string &date)
        {
            const le::Root &root = view.root();
            std::vector<le::StaTimingPathId> ids;
            for (const std::string &word : parsed.list("-stored"))
            {
                const auto id = view.resolve_token<le::StaTimingPathId>(word);
                if (!id)
                    return fail("STA-RPT-003", std::format("-stored: {} isn't a path of a snapshot ([get_sta_timing_paths])", word));
                ids.push_back(*id);
            }

            // Units as the scenario's mode has them; the session's when that is gone.
            const auto scenario_of = [&](le::StaTimingPathId id)
            {
                return root.get_sta_scenario(root.get_sta_timing_path(id)->scenario);
            };
            const le::StaScenarioData *first = ids.empty() ? nullptr : scenario_of(ids.front());
            const le::StaModeData *mode = first ? root.get_sta_mode(first->mode) : nullptr;
            util::UserUnits units;
            for (const Quantity q : {Quantity::time, Quantity::capacitance})
                units.set_scale(q, model::shown_unit(q, mode ? *mode : le::StaModeData{}, view.user_units()));
            const double time = units.scale(Quantity::time);
            const auto s = settings(parsed, model::options(root), time);
            if (!s)
                return std::unexpected(s.error());

            // Setup first, else in the order given.
            std::vector<Section> sections{{nullptr, late, {}, {}}, {nullptr, early, {}, {}}};
            std::vector<std::string> scenarios, designs;
            std::vector<le::StaSnapshotId> snapshots;
            const auto add = [](auto &all, const auto &x)
            {
                if (std::ranges::find(all, x) == all.end())
                    all.push_back(x);
            };
            for (const le::StaTimingPathId id : ids)
            {
                const le::StaScenarioData *scenario = scenario_of(id);
                add(snapshots, root.get_sta_timing_path(id)->snapshot);
                results::StoredPath stored = results::from_objects(root, id);
                Reported r{scenario ? scenario->name : "(deleted)", std::move(stored.names), std::move(stored.path)};
                add(scenarios, r.scenario);
                sections[r.path.check.mm == late ? 0 : 1].paths.push_back(std::move(r));
            }
            std::erase_if(sections, [](const Section &x) { return x.paths.empty(); });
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
                    shown[i + 1] = std::format("{} path{}", ids.size(), ids.size() == 1 ? "" : "s");
            std::string out = header("sta_paths", shown, joined(designs), scenarios,
                                     std::format("times in {}, loads in {}", units.name(Quantity::time), units.name(Quantity::capacitance)), date) +
                              made + "\n";
            if (sections.empty())
                return out + "No path found.\n";
            const Printer printer(*s, time, units.name(Quantity::time), units.scale(Quantity::capacitance), 1, scenarios.size() > 1);
            return out + printer.all(sections);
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
        for (const Scenario &scenario : scenarios)
        {
            const search::Slacks &slacks = *scenario.slacks;
            search::PathQuery q{.setup = s->setup && scenario.setup,
                                .hold = s->hold && scenario.hold,
                                .max_paths = s->count,
                                .nworst = s->per_endpoint,
                                .unique_pins = s->distinct_routes,
                                .slack_lesser_than = s->below,
                                .slack_greater_than = s->above};
            if (!selection->narrow(q, slacks, scenario.mode))
                continue;
            const auto names_here = std::make_shared<const LiveNames>(slacks);
            for (TimingPath &p : search::find_paths(slacks, q, &engine.executor(), &engine.messages()))
            {
                const std::string group = s->by_group ? slacks.group_name(p.check.group) : std::string();
                const Scenario *own = s->by_scenario ? &scenario : nullptr;
                auto at = std::ranges::find_if(sections, [&](const Section &x) { return x.scenario == own && x.mm == p.check.mm && x.group == group; });
                if (at == sections.end())
                    at = sections.insert(at, {own, p.check.mm, group, {}});
                at->paths.push_back({scenario.name, names_here, std::move(p)});
            }
        }
        // Scenario by scenario if asked; setup first; groups in the order they came up.
        std::ranges::stable_sort(sections, [](const Section &a, const Section &b)
                                 { return a.scenario == b.scenario ? a.mm > b.mm : std::less<>()(a.scenario, b.scenario); });
        const auto worse = [](const Reported &a, const Reported &b) { return a.path.slack() < b.path.slack(); };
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
        }
        util::UserUnits units;
        units.set_scale(Quantity::time, time);
        units.set_scale(Quantity::capacitance, capacitance);
        std::string out = header("sta_paths", args, (*netlist)->top_name(), names,
                                 std::format("times in {}, loads in {}", units.name(Quantity::time), units.name(Quantity::capacitance)), date) + "\n";
        if (sections.empty())
            return out + "No path found.\n";
        const Printer printer(*s, time, units.name(Quantity::time), capacitance, (options.transition_upper_pct - options.transition_lower_pct) / 100, scenarios.size() > 1);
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
            index += section.paths.size();
        }
        empty_until(nullptr);
        return out;
    }
}
