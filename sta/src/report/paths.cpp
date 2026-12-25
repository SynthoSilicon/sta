#include "report/paths.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/table.hpp"
#include "search/paths.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <array>
#include <cctype>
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
                for (const char *flag : {"-from", "-rise_from", "-fall_from", "-to", "-rise_to", "-fall_to"})
                    s.flags.push_back({.name = flag, .type = T::objects});
                for (const char *flag : {"-through", "-rise_through", "-fall_through"})
                    s.flags.push_back({.name = flag, .type = T::objects, .repeatable = true});
                for (const char *flag : {"-in_group", "-scenarios", "-split_by", "-columns"})
                    s.flags.push_back({.name = flag, .type = T::list});
                s.flags.push_back({.name = "-check", .type = T::string});
                for (const char *flag : {"-count", "-per_endpoint", "-digits"})
                    s.flags.push_back({.name = flag, .type = T::integer});
                // In the report's units, which depend on -scenarios.
                for (const char *flag : {"-slack_below", "-slack_above"})
                    s.flags.push_back({.name = flag, .type = T::real});
                for (const char *flag : {"-distinct_routes", "-with_clocks", "-with_master_clocks", "-split_nets", "-list"})
                    s.flags.push_back({.name = flag, .type = T::flag});
                s.exclusive = {{"-from", "-rise_from", "-fall_from"}, {"-to", "-rise_to", "-fall_to"}};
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
            const std::string check = args.text("-check", "setup");
            if (check != "setup" && check != "hold" && check != "both")
                return fail("STA-RPT-001", std::format("-check {}: expected one of setup, hold, both", check));
            out.setup = check != "hold";
            out.hold = check != "setup";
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

        // What a -from, -through or -to names, in any mode.
        struct Named
        {
            sdc::CompiledTargets targets;
            // Clocks of one mode only, from tokens.
            std::vector<std::pair<le::StaModeId, std::string>> mode_clocks;
            le::StaRiseFall rf = le::StaRiseFall::BOTH;

            search::PointSet in(const search::ClockNetwork &network, le::StaModeId mode) const
            {
                sdc::CompiledTargets t = targets;
                for (const auto &[m, name] : mode_clocks)
                    if (m == mode)
                        t.clocks.push_back(name);
                return search::PointSet::of(network, t, rf);
            }
        };

        class Resolver
        {
        public:
            Resolver(const le::ext::ReadView &view, const FlatNetlist &netlist, std::set<le::StaModeId> modes)
                : view_(view), n_(netlist), modes_(std::move(modes))
            {
            }

            // `through`: nets rather than clocks.
            Result<Named> operator()(std::string_view flag, const std::vector<std::string> &words, bool through) const
            {
                Named out;
                out.rf = flag.starts_with("-rise") ? le::StaRiseFall::RISE : flag.starts_with("-fall") ? le::StaRiseFall::FALL : le::StaRiseFall::BOTH;
                if (words.empty())
                    return fail("STA-RPT-003", std::format("{} names no object", flag));
                for (const std::string &word : words)
                    if (auto ok = add(flag, word, through, out); !ok)
                        return std::unexpected(ok.error());
                return out;
            }

        private:
            const le::ext::ReadView &view_;
            const FlatNetlist &n_;
            std::set<le::StaModeId> modes_;

            static bool is_token(std::string_view word)
            {
                const std::size_t colon = word.find(':');
                return colon != std::string_view::npos && colon != 0 &&
                       std::ranges::all_of(word.substr(0, colon), [](char c) { return std::islower(static_cast<unsigned char>(c)) || c == '_'; });
            }

            Result<void> add(std::string_view flag, const std::string &word, bool through, Named &out) const
            {
                // A nested list ([list [get_ports a] [get_ports {b c}]]): its elements.
                if (word.find_first_of(" \t\n{") != std::string::npos)
                    if (auto inner = util::split_tcl_list(word); inner && (inner->size() != 1 || inner->front() != word))
                    {
                        for (const std::string &w : *inner)
                            if (auto ok = add(flag, w, through, out); !ok)
                                return ok;
                        return {};
                    }
                return is_token(word) ? token(flag, word, through, out) : name(flag, word, through, out);
            }

            Result<void> token(std::string_view flag, const std::string &word, bool through, Named &out) const
            {
                const auto resolved = view_.resolve_occurrence_token(word);
                if (!resolved)
                    return fail("STA-RPT-003", std::format("{}: {}", flag, resolved.error()));
                const le::ObjectId &id = resolved->id;
                const le::Occurrence &occurrence = resolved->occurrence;
                const auto missing = [&] { return fail("STA-RPT-003", std::format("{}: {} isn't in the timed design {}", flag, word, n_.top_name())); };
                if (const auto *clock = std::get_if<le::StaClockId>(&id); clock && !through)
                {
                    const le::StaClockData &data = *view_.root().get_sta_clock(*clock);
                    if (!modes_.contains(data.mode))
                        return fail("STA-RPT-003", std::format("{}: {} isn't a clock of a scenario reported here", flag, word));
                    out.mode_clocks.emplace_back(data.mode, data.name);
                    return {};
                }
                if (const auto *instance = std::get_if<le::InstanceId>(&id))
                {
                    if (const Index leaf = n_.instance({*instance, occurrence}); leaf != netlist::none)
                    {
                        out.targets.instances.push_back(leaf);
                        return {};
                    }
                    le::Occurrence path = occurrence;
                    path.path.push_back(*instance);
                    const Index hier = n_.hier_instance(path);
                    return hier == netlist::none || hier == 0 ? missing() : block(flag, hier, through, out);
                }
                if (const auto *pin = std::get_if<le::PinId>(&id))
                {
                    const Index leaf = n_.pin({*pin, occurrence});
                    if (leaf == netlist::none)
                    {
                        const bool hier = std::ranges::any_of(n_.hier_pins(), [&](const netlist::HierPin &p)
                                                              { return p.pin == *pin && n_.path(n_.hier_instances()[p.hier_instance].parent) == occurrence; });
                        return hier ? hier_pin(flag, word) : missing();
                    }
                    out.targets.pins.push_back(leaf);
                    return {};
                }
                if (const auto *port = std::get_if<le::PortId>(&id))
                {
                    const Index p = n_.port(*port);
                    if (p == netlist::none)
                        return missing();
                    out.targets.pins.push_back(p);
                    return {};
                }
                if (const auto *net = std::get_if<le::NetId>(&id); net && through)
                {
                    const Index flat = n_.net({*net, occurrence});
                    if (flat == netlist::none)
                        return missing();
                    out.targets.nets.push_back(flat);
                    return {};
                }
                return wrong(flag, std::format("{} isn't", word), through);
            }

            // In the order SDC looks names up in: clocks, ports, pins, cells, nets.
            Result<void> name(std::string_view flag, const std::string &word, bool through, Named &out) const
            {
                if (!through)
                    for (const le::StaModeId mode : modes_)
                        for (const le::StaClockId clock : view_.root().get_sta_mode_clocks(mode))
                            if (view_.root().get_sta_clock(clock)->name == word)
                            {
                                out.targets.clocks.push_back(word);
                                return {};
                            }
                if (const Index pin = n_.find_pin(word); pin != netlist::none)
                    out.targets.pins.push_back(pin);
                else if (n_.find_hier_pin(word) != netlist::none)
                    return hier_pin(flag, word);
                else if (const Index instance = n_.find_instance(word); instance != netlist::none)
                    out.targets.instances.push_back(instance);
                else if (const Index hier = n_.find_hier_instance(word); hier != netlist::none && hier != 0)
                    return block(flag, hier, through, out);
                else if (const Index net = through ? n_.find_net(word) : netlist::none; net != netlist::none)
                    out.targets.nets.push_back(net);
                else
                    return wrong(flag, std::format("nothing is named {} that is", word), through);
                return {};
            }

            static Result<void> wrong(std::string_view flag, const std::string &what, bool through)
            {
                return fail("STA-RPT-003", std::format("{}: {} a {}port, pin or cell{}", flag, what, through ? "" : "clock, ", through ? ", or a net" : ""));
            }
            static Result<void> hier_pin(std::string_view flag, const std::string &word)
            {
                return fail("STA-RPT-003", std::format("{}: {} is a hierarchical cell's pin, which timing doesn't stop at: name leaf pins or a net", flag, word));
            }

            // A hierarchical cell: from or to the leaf cells in it.
            Result<void> block(std::string_view flag, Index hier, bool through, Named &out) const
            {
                if (through)
                    return fail("STA-RPT-003", std::format("{}: {} is a hierarchical cell: name its leaf cells or pins", flag, n_.hier_instances()[hier].name));
                for (Index i = 0; i < n_.instances().size(); ++i)
                    for (Index h = n_.instances()[i].hier_parent; h != netlist::none; h = n_.hier_instances()[h].parent)
                        if (h == hier)
                        {
                            out.targets.instances.push_back(i);
                            break;
                        }
                return {};
            }
        };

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
            const Scenario *scenario;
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

        const char *edge_name(int rf) { return rf == rise ? "rise" : "fall"; }
        const char *check_side(int mm) { return mm == late ? "setup" : "hold"; }

        // Names, as the design and its libraries have them.
        class Text
        {
        public:
            explicit Text(const search::Slacks &slacks) : leaves_(*slacks.inputs().binding[late]->leaves), network_(slacks.arrivals().clocks().network()), graph_(network_.graph()), n_(graph_.netlist()), annotations_(slacks.arrivals().clocks().delays_ptr()->annotations()) {}

            const netlist::FlatPin &flat(VertexId v) const { return n_.pins()[graph_.vertices()[v].pin]; }
            std::string name(VertexId v) const { return n_.pin_name(graph_.vertices()[v].pin); }
            // The arc between two pins of a cell: "u1/A -> Z".
            std::string arc(VertexId from, VertexId to) const
            {
                std::string out = name(to);
                if (const netlist::FlatPin &p = flat(to); !p.is_port())
                    out.erase(0, n_.instances()[p.instance].name.size() + 1);
                return name(from) + " -> " + out;
            }
            // The cell a pin is on; nothing for a port.
            std::string reference(VertexId v) const
            {
                const netlist::FlatPin &p = flat(v);
                if (p.is_port())
                    return "";
                const liberty::CompiledCell *c = leaves_.leaves[p.instance].cell;
                return c ? c->name : "black box";
            }
            std::string net(VertexId v) const
            {
                const Index net = flat(v).net;
                return net == netlist::none ? "" : n_.nets()[net].name;
            }
            /// @brief Whether the pin drives a net: only then a point has a fanout and a load.
            bool drives(VertexId v) const { return graph_.vertices()[v].drives && flat(v).net != netlist::none; }
            bool through_cell(const PathPoint &p) const { return p.edge != graph::none && graph_.edges()[p.edge].kind == graph::EdgeKind::cell; }
            const search::Clock &clock(int c) const { return network_.clocks()[static_cast<std::size_t>(c)]; }
            // "clk rise".
            std::string clock_edge(int c, int edge) const { return c < 0 ? "none" : std::format("{} {}", clock(c).name, edge_name(edge)); }
            /// @brief Whether the user gave the library check's time, or adds to it.
            bool annotated(const search::Check &c) const
            {
                const delaycalc::Annotations::Given *given = c.check != graph::none && annotations_ ? annotations_->check(c.check) : nullptr;
                return given && given->any(c.mm, c.rf);
            }
            // An integrated clock-gating cell's, or (without a library check) a plain gate's.
            bool gates_clock(const search::Check &check) const
            {
                if (check.check == graph::none)
                    return true;
                const netlist::FlatPin &p = flat(check.endpoint);
                const liberty::CompiledCell *c = p.is_port() ? nullptr : n_.instances()[p.instance].shape;
                return c && c->is_clock_gate;
            }
            std::string check_name(const search::Check &c) const
            {
                switch (c.kind)
                {
                case CheckKind::setup:
                    return gates_clock(c) ? "clock gating setup" : "setup";
                case CheckKind::hold:
                    return gates_clock(c) ? "clock gating hold" : "hold";
                case CheckKind::recovery:
                    return "recovery";
                case CheckKind::removal:
                    return "removal";
                case CheckKind::data_setup:
                    return "data setup";
                case CheckKind::data_hold:
                    return "data hold";
                case CheckKind::nochange_setup:
                    return "no-change setup";
                case CheckKind::nochange_hold:
                    return "no-change hold";
                case CheckKind::output:
                    break;
                }
                return check_side(c.mm);
            }

        private:
            const netlist::LeafCells &leaves_;
            const search::ClockNetwork &network_;
            const graph::TimingGraph &graph_;
            const FlatNetlist &n_;
            const delaycalc::Annotations *annotations_;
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
                const Text t(*r.scenario->slacks);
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
                field("Scenario:", r.scenario->name);
                field("Group:", r.scenario->slacks->group_name(c.group));
                const bool hidden = p.slack() < 0 && value(p.slack()).find_first_not_of("0.") == std::string::npos;
                field("Status:", p.slack() >= 0 ? "pass" : hidden ? "fail, by less than the digits shown" : "fail");
                out += rule + "\n" + table.text();
                return out + "Slack\n" + rule + slack_lines(p, t, launch, outside) + rule + "\n";
            }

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
                    const Text t(*r.scenario->slacks);
                    std::vector<std::string> cells{std::to_string(index++), value(p.slack()), t.check_name(p.check), r.scenario->slacks->group_name(p.check.group)};
                    if (many_)
                        cells.push_back(r.scenario->name);
                    cells.push_back(t.name(p.points.front().vertex) + " " + edge_name(p.points.front().rf));
                    cells.push_back(t.name(p.check.endpoint) + " " + edge_name(p.check.rf));
                    table.row(std::move(cells));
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
                const Text &t;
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
                    bool wire_annotated = false;
                    const auto annotated = [](bool is) { return is ? ", annotated" : ""; };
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
                                                .properties = std::string(edge_name(p.rf)) + (i < shared ? ", shared" : "") + annotated(p.annotated || wire_annotated), .reference = t.reference(p.vertex),
                                                .name = t.arc(points[i - 1].vertex, p.vertex)});
                            wire.reset();
                            crosstalk.reset();
                            wire_annotated = false;
                        }
                        else
                        {
                            const bool ideal = some(p.network_latency);
                            const double delay = p.incr - p.network_latency;
                            if (split)
                                printer.add(table, {.wire = delay, .derate = p.derate, .crosstalk = p.crosstalk, .slew = p.slew,
                                                    .fanout = points[i - 1].fanout, .total = p.arrival - p.network_latency - zero,
                                                    .properties = std::string(edge_name(p.rf)) + (p.rc ? ", RC" : "") + annotated(p.annotated),
                                                    .name = t.net(points[i - 1].vertex)});
                            if (!enters || ideal)
                                pin(p, fanout(points, i), std::nullopt, split ? std::nullopt : std::optional(delay), (ideal ? printer.ideal_latency(p.network_latency) : "") + annotated(!split && p.annotated));
                            else if (!split)
                            {
                                wire = delay;
                                crosstalk = p.crosstalk;
                                wire_annotated = p.annotated;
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
            void print_clock(Table &table, const Text &t, const char *title, const ClockWay &way, std::size_t shared) const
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
            std::string relation_name(const search::Check &c, const search::Tag &launch, const Text &t) const
            {
                if (c.delay)
                    return c.mm == late ? "maximum delay" : "minimum delay";
                if (launch.clock == c.clock && launch.edge == c.clock_edge && c.clock >= 0)
                {
                    const search::Clock &clock = t.clock(c.clock);
                    const double periods = c.relation / clock.period, whole = std::round(periods);
                    if (std::abs(periods - whole) < 1e-6)
                        return whole == 0             ? "same edge of " + clock.name
                               : std::abs(whole) == 1 ? "one period of " + clock.name
                                                      : std::format("{:.0f} periods of {}", std::abs(whole), clock.name);
                }
                return std::format("{} at {} to {} at {}", t.clock_edge(launch.clock, launch.edge), value(c.launch_edge), t.clock_edge(c.clock, c.clock_edge),
                                   value(c.launch_edge + c.relation));
            }

            // Amounts that add up to the slack.
            std::string slack_lines(const TimingPath &p, const Text &t, double launch, double outside) const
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
                                                     (t.annotated(c) ? ", annotated" : ""));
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

    Result<std::string> report_paths(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_paths", args);
        if (!parsed)
            return std::unexpected(parsed.error());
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
        std::set<le::StaModeId> modes;
        for (const le::StaScenarioId id : *ids)
            modes.insert(root.get_sta_scenario(id)->mode);
        const Resolver resolve(view, **netlist, modes);
        std::optional<Named> from, to;
        std::vector<Named> through;
        for (const auto &[flag, value] : parsed->all_of({"-from", "-rise_from", "-fall_from", "-through", "-rise_through", "-fall_through", "-to", "-rise_to", "-fall_to"}))
        {
            const bool is_through = flag.ends_with("through");
            auto named = resolve(flag, value->list, is_through);
            if (!named)
                return std::unexpected(named.error());
            if (is_through)
                through.push_back(std::move(*named));
            else
                (flag.ends_with("from") ? from : to) = std::move(*named);
        }

        std::vector<Scenario> scenarios;
        std::set<std::string> known;
        std::vector<std::string> names;
        for (const le::StaScenarioId id : *ids)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(id);
            auto slacks = engine.slacks(view, id);
            if (!slacks)
                return fail(slacks.error().id, std::format("scenario {}: {}", data.name, slacks.error().text));
            for (int g = 0; g < (*slacks)->group_count(); ++g)
                known.insert((*slacks)->group_name(g));
            names.push_back(data.name);
            scenarios.push_back({id, data.name, data.mode, data.setup, data.hold, std::move(*slacks)});
        }
        std::set<std::string> groups;
        for (std::string name : parsed->list("-in_group"))
        {
            if (!known.contains(name))
                return fail("STA-RPT-004", std::format("-in_group: there is no path group {}", name));
            groups.insert(std::move(name));
        }
        if (parsed->has("-in_group") && groups.empty())
            return fail("STA-RPT-001", "-in_group is empty");

        // The worst of each scenario and group, then the worst of those in each
        // list the report has: the limits count per list.
        std::vector<Section> sections;
        for (const Scenario &scenario : scenarios)
        {
            const search::Slacks &slacks = *scenario.slacks;
            const search::ClockNetwork &network = slacks.arrivals().clocks().network();
            search::PathQuery q{.setup = s->setup && scenario.setup,
                                .hold = s->hold && scenario.hold,
                                .max_paths = s->count,
                                .nworst = s->per_endpoint,
                                .unique_pins = s->distinct_routes,
                                .slack_lesser_than = s->below,
                                .slack_greater_than = s->above};
            if (from)
                q.from = from->in(network, scenario.mode);
            if (to)
                q.to = to->in(network, scenario.mode);
            for (const Named &t : through)
                q.through.push_back(t.in(network, scenario.mode));
            for (int g = 0; g < slacks.group_count(); ++g)
                if (groups.contains(slacks.group_name(g)))
                    q.groups.push_back(g);
            // None of the groups asked for is in this scenario.
            if (!groups.empty() && q.groups.empty())
                continue;
            for (TimingPath &p : search::find_paths(slacks, q, &engine.executor(), &engine.messages()))
            {
                const std::string group = s->by_group ? slacks.group_name(p.check.group) : std::string();
                const Scenario *own = s->by_scenario ? &scenario : nullptr;
                auto at = std::ranges::find_if(sections, [&](const Section &x) { return x.scenario == own && x.mm == p.check.mm && x.group == group; });
                if (at == sections.end())
                    at = sections.insert(at, {own, p.check.mm, group, {}});
                at->paths.push_back({&scenario, std::move(p)});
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
            if (s->list)
                out += printer.list(section, index);
            else
                for (std::size_t i = 0; i < section.paths.size(); ++i)
                    out += printer.full(section.paths[i], index + i);
            index += section.paths.size();
        }
        empty_until(nullptr);
        return out;
    }
}
