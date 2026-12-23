#include "report/timing.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/formatter.hpp"
#include "sdc/args.hpp"
#include "search/paths.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <cctype>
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

        // Options the plan has but STA can't honour yet, and what brings them.
        struct Later
        {
            const char *flag;
            sdc::ArgType type;
            const char *what;
        };
        constexpr Later later[] = {
            {"-crosstalk_delta", sdc::ArgType::flag, "crosstalk analysis (STA-122)"},
            {"-variation", sdc::ArgType::flag, "statistical variation (STA-112)"},
            {"-pba_mode", sdc::ArgType::string, "path-based analysis (STA-066 and later)"},
            {"-paths", sdc::ArgType::list, "timing path objects (STA-069)"},
        };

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
                for (const char *flag : {"-group", "-scenarios"})
                    s.flags.push_back({.name = flag, .type = T::list});
                for (const char *flag : {"-delay_type", "-path_type"})
                    s.flags.push_back({.name = flag, .type = T::string});
                for (const char *flag : {"-max_paths", "-nworst", "-significant_digits"})
                    s.flags.push_back({.name = flag, .type = T::integer});
                // In the report's units, which depend on -scenarios.
                for (const char *flag : {"-slack_lesser_than", "-slack_greater_than"})
                    s.flags.push_back({.name = flag, .type = T::real});
                for (const char *flag : {"-unique_pins", "-input_pins", "-nets", "-transition_time", "-capacitance", "-derate", "-nosplit", "-per_group", "-per_scenario"})
                    s.flags.push_back({.name = flag, .type = T::flag});
                for (const Later &l : later)
                    s.flags.push_back({.name = l.flag, .type = l.type});
                s.exclusive = {{"-from", "-rise_from", "-fall_from"}, {"-to", "-rise_to", "-fall_to"}};
                return s;
            }();
            return out;
        }

        enum class PathType
        {
            full,
            full_clock,
            full_clock_expanded,
            short_path,
            end,
            summary,
        };

        struct Settings
        {
            PathType type = PathType::full;
            bool setup = true, hold = false;
            std::size_t max_paths = 1, nworst = 1;
            bool unique_pins = false;
            // The lists the paths are in, besides one per analysis.
            bool per_group = false, per_scenario = false;
            int digits = 3;
            bool input_pins = false, nets = false, transition = false, capacitance = false, derate = false, nosplit = false;
            std::optional<double> lesser, greater;
        };

        template <typename Value>
        Result<Value> choice(const sdc::ParsedArgs &args, const char *flag, std::initializer_list<std::pair<const char *, Value>> values)
        {
            const std::string text = args.text(flag, values.begin()->first);
            std::string all;
            for (const auto &[name, value] : values)
            {
                if (text == name)
                    return value;
                all += (all.empty() ? "" : ", ") + std::string(name);
            }
            return fail("STA-RPT-001", std::format("{} {}: expected one of {}", flag, text, all));
        }

        Result<Settings> settings(const sdc::ParsedArgs &args, const le::StaAnalysisData &options, double time)
        {
            for (const Later &l : later)
                if (args.has(l.flag))
                    return fail("STA-RPT-002", std::format("{} needs {}, which STA doesn't have yet", l.flag, l.what));
            Settings out;
            const auto type = choice<PathType>(args, "-path_type",
                                               {{"full", PathType::full},
                                                {"full_clock", PathType::full_clock},
                                                {"full_clock_expanded", PathType::full_clock_expanded},
                                                {"short", PathType::short_path},
                                                {"end", PathType::end},
                                                {"summary", PathType::summary}});
            if (!type)
                return std::unexpected(type.error());
            out.type = *type;
            // Bit 0: setup, bit 1: hold.
            const auto delay = choice<int>(args, "-delay_type", {{"max", 1}, {"min", 2}, {"min_max", 3}});
            if (!delay)
                return std::unexpected(delay.error());
            out.setup = *delay & 1;
            out.hold = *delay & 2;
            out.per_group = args.has("-per_group");
            out.per_scenario = args.has("-per_scenario");
            for (const char *flag : {"-max_paths", "-nworst"})
                if (args.has(flag) && args.integer(flag) < 1)
                    return fail("STA-RPT-001", std::format("{} {}: expected 1 or more", flag, args.integer(flag)));
            out.nworst = static_cast<std::size_t>(args.integer("-nworst", 1));
            out.max_paths = static_cast<std::size_t>(args.integer("-max_paths", args.integer("-nworst", 1)));
            const std::int64_t digits = args.integer("-significant_digits", options.report_significant_digits);
            if (digits < 0 || digits > 15)
                return fail("STA-RPT-001", std::format("-significant_digits {}: expected 0 to 15", digits));
            out.digits = static_cast<int>(digits);
            out.unique_pins = args.has("-unique_pins");
            // Each delay has its own derate, so each needs its own line.
            out.input_pins = args.has("-input_pins") || args.has("-derate");
            out.nets = args.has("-nets");
            out.transition = args.has("-transition_time");
            out.capacitance = args.has("-capacitance");
            out.derate = args.has("-derate");
            out.nosplit = args.has("-nosplit");
            if (args.has("-slack_lesser_than"))
                out.lesser = args.number("-slack_lesser_than") * time;
            if (args.has("-slack_greater_than"))
                out.greater = args.number("-slack_greater_than") * time;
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
        // Paths printed together, worst first: of one analysis; with -per_group
        // of one path group, and with -per_scenario of one scenario.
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
            Printer(const Settings &settings, double time, double capacitance, double transition, bool many)
                : s_(settings), time_(time), capacitance_(capacitance), transition_(transition), many_(many)
            {
            }

            std::string full(const Reported &r) const
            {
                const TimingPath &p = r.path;
                const Text t(*r.scenario->slacks);
                const search::Check &c = p.check;
                std::string out;
                out += std::format("Startpoint: {} ({})\n", t.startpoint(p), t.start_kind(p));
                out += std::format("Endpoint:   {} ({})\n", t.endpoint(p), t.end_kind(p));
                if (many_)
                    out += std::format("Scenario:   {}\n", r.scenario->name);
                out += std::format("Path Group: {}\nPath Type:  {} (GBA)\n\n", r.scenario->slacks->group_name(c.group), c.mm == late ? "max" : "min");

                Table table(columns(), s_.nosplit);
                const search::Tag tag = search::Arrivals::tag(c.launch);
                const double launch = c.launch_edge;
                // Without a clock there are no lines for it, nor for its latency
                // where -ignore_clock_latency leaves that out.
                if (tag.clock >= 0)
                    clock_line(table, t, tag.clock, tag.edge, launch);
                std::size_t first = 0;
                if (p.start == Fanin::Kind::start)
                {
                    if (tag.clock >= 0 && !tag.no_latency)
                        latency_line(table, t.clock(tag.clock).propagated, p.input_reference, launch + p.input_reference);
                    if (tag.clock >= 0 || p.input_external != 0)
                        line(table, "input external delay", p.input_external, launch + p.input_reference + p.input_external);
                    // The rest of the arrival, the port's drive, is the port's own.
                    PathPoint port = p.points.front();
                    port.incr -= p.input_reference + p.input_external;
                    Walk walk{*this, table, t, c.mm, launch};
                    walk.point(port, true);
                    first = 1;
                }
                else if (!p.launch_clock.empty() && p.start != Fanin::Kind::source && expand(p.launch_origin))
                {
                    clock_way(table, t, p.launch_clock, p.launch_origin, c.mm, launch);
                    first = 1; // the last pin of the clock's way
                }
                else if (!p.launch_clock.empty())
                    latency_line(table, p.launch_origin.propagated, p.launch_clock.back().arrival, launch + p.launch_clock.back().arrival);
                {
                    Walk walk{*this, table, t, c.mm, launch};
                    for (std::size_t i = first; i < p.points.size(); ++i)
                    {
                        PathPoint x = p.points[i];
                        // The clock's own latency has its lines above.
                        if (i == 0 && !p.launch_clock.empty())
                            x.incr -= p.launch_clock.back().arrival;
                        if (s_.type != PathType::short_path || i == 0 || i + 1 == p.points.size())
                            walk.point(x, i == 0 || i + 1 == p.points.size());
                        else
                            walk.skip(x);
                    }
                }
                line(table, "data arrival time", std::nullopt, launch + c.arrival);
                table.blank();

                const double capture = launch + c.relation;
                if (c.delay)
                {
                    // From the launch edge on, not from a capture edge.
                    if (launch != 0)
                        clock_line(table, t, tag.clock, tag.edge, launch);
                    line(table, c.mm == late ? "max_delay" : "min_delay", c.relation, capture);
                }
                else
                    clock_line(table, t, c.clock, c.clock_edge, capture);
                if (c.clock < 0 || c.no_latency)
                    ; // no latency counts
                else if (!p.capture_clock.empty() && expand(p.capture_origin))
                    clock_way(table, t, p.capture_clock, p.capture_origin, 1 - c.mm, capture);
                else
                {
                    latency_line(table, p.capture_clock.empty() ? t.clock(c.clock).propagated : p.capture_origin.propagated, c.clock_arrival, capture + c.clock_arrival);
                    if (!p.capture_clock.empty())
                    {
                        PathPoint pin = p.capture_clock.back();
                        pin.incr = 0;
                        pin.edge = graph::none; // its delay is in the line above
                        Walk walk{*this, table, t, 1 - c.mm, capture};
                        walk.point(pin, true);
                    }
                }
                double required = capture + c.clock_arrival;
                const double sign = c.mm == late ? -1 : 1;
                if (c.uncertainty != 0)
                    line(table, "clock uncertainty", sign * c.uncertainty, required += sign * c.uncertainty);
                const double value = c.kind == CheckKind::output ? -c.value : sign * c.value;
                required += value;
                if (c.clock >= 0 || c.kind != CheckKind::output || value != 0)
                    add(table, {.name = t.check_name(c), .derate = c.check != graph::none ? std::optional(c.derate) : std::nullopt, .incr = value, .path = required});
                line(table, "data required time", std::nullopt, launch + c.required);
                table.rule();
                line(table, "data required time", std::nullopt, launch + c.required);
                line(table, "data arrival time", std::nullopt, -(launch + c.arrival));
                table.rule();
                const std::string slack = number(p.slack() / time_, s_.digits);
                const bool hidden = p.slack() < 0 && slack.find_first_not_of("0.") == std::string::npos;
                line(table, p.slack() >= 0 ? "slack (MET)" : hidden ? "slack (VIOLATED: increase significant digits)" : "slack (VIOLATED)", std::nullopt, p.slack());
                return out + table.text() + "\n\n";
            }

            // One line per path: -path_type end and summary.
            std::string lines(const Section &section) const
            {
                const bool end = s_.type == PathType::end;
                std::vector<Column> columns;
                if (!end)
                    columns.push_back({.title = "Startpoint", .left = true, .min_width = 24});
                columns.push_back({.title = "Endpoint", .left = true, .min_width = 24});
                if (!s_.per_group)
                    columns.push_back({.title = "Path Group", .left = true});
                const bool scenarios = many_ && !section.scenario;
                if (scenarios)
                    columns.push_back({.title = "Scenario", .left = true});
                if (end)
                {
                    columns.push_back({.title = "Path Delay"});
                    columns.push_back({.title = "Path Required"});
                }
                columns.push_back({.title = "Slack", .min_width = 9});
                Table table(columns, s_.nosplit);
                for (const Reported &r : section.paths)
                {
                    const TimingPath &p = r.path;
                    const Text t(*r.scenario->slacks);
                    std::vector<std::string> cells;
                    if (!end)
                        cells.push_back(t.pin(p.points.front().vertex) + " " + letter(p.points.front().rf));
                    cells.push_back(t.pin(p.check.endpoint) + " " + letter(p.check.rf));
                    if (!s_.per_group)
                        cells.push_back(r.scenario->slacks->group_name(p.check.group));
                    if (scenarios)
                        cells.push_back(r.scenario->name);
                    if (end)
                    {
                        cells.push_back(value(p.check.launch_edge + p.check.arrival));
                        cells.push_back(value(p.check.launch_edge + p.check.required));
                    }
                    cells.push_back(value(p.slack()));
                    table.row(std::move(cells));
                }
                std::string out = section.mm == late ? "Path Type:  max (GBA)\n" : "Path Type:  min (GBA)\n";
                if (s_.per_group)
                    out = std::format("Path Group: {}\n", section.group) + out;
                if (many_ && section.scenario)
                    out = std::format("Scenario:   {}\n", section.scenario->name) + out;
                return out + "\n" + table.text() + "\n\n";
            }

        private:
            const Settings &s_;
            double time_, capacitance_, transition_;
            bool many_;

            static const char *letter(int rf) { return rf == rise ? "r" : "f"; }
            std::string value(double time) const { return number(time / time_, s_.digits); }

            // Names, as the design and its libraries have them.
            class Text
            {
            public:
                explicit Text(const search::Slacks &slacks)
                    : slacks_(slacks), network_(slacks.arrivals().clocks().network()), graph_(network_.graph()), n_(graph_.netlist())
                {
                }

                const netlist::FlatPin &flat(VertexId v) const { return n_.pins()[graph_.vertices()[v].pin]; }
                std::string name(VertexId v) const { return n_.pin_name(graph_.vertices()[v].pin); }
                bool drives(VertexId v) const { return graph_.vertices()[v].drives; }
                // "u1/Z (INV_X1)", "clk (in)".
                std::string pin(VertexId v) const
                {
                    const netlist::FlatPin &p = flat(v);
                    if (p.is_port())
                        return name(v) + (p.direction == netlist::PinDirection::input ? " (in)" : p.direction == netlist::PinDirection::output ? " (out)" : " (inout)");
                    const liberty::CompiledCell *cell = n_.instances()[p.instance].cell;
                    return std::format("{} ({})", name(v), cell ? cell->name : "black box");
                }
                std::string net(VertexId v) const
                {
                    const Index net = flat(v).net;
                    return net == netlist::none ? "" : n_.nets()[net].name + " (net)";
                }
                const search::Clock &clock(int c) const { return network_.clocks()[static_cast<std::size_t>(c)]; }
                // A cell for its pins that take part in a check; else the pin.
                std::string place(VertexId v) const
                {
                    const netlist::FlatPin &p = flat(v);
                    return p.is_port() ? name(v) : n_.instances()[p.instance].name;
                }
                static std::string clocked(const std::string &by) { return by.empty() ? " without a clock" : " clocked by " + by; }
                static std::string register_kind(const liberty::CompiledCell *cell, int rf, bool opening)
                {
                    using R = le::LibertyRegisterClass;
                    if (cell && (cell->register_class == R::LATCH || cell->register_class == R::LATCH_BANK))
                        return std::format("{} level-sensitive latch", (rf == rise) == opening ? "positive" : "negative");
                    return std::format("{} edge-triggered flip-flop", rf == rise ? "rising" : "falling");
                }
                const liberty::CompiledCell *cell(VertexId v) const
                {
                    const netlist::FlatPin &p = flat(v);
                    return p.is_port() ? nullptr : n_.instances()[p.instance].cell;
                }

                std::string startpoint(const TimingPath &p) const
                {
                    switch (p.start)
                    {
                    case Fanin::Kind::launch:
                        return place(p.points.front().vertex);
                    case Fanin::Kind::source:
                    case Fanin::Kind::clock:
                        return name(p.launch_clock.front().vertex);
                    case Fanin::Kind::start:
                    case Fanin::Kind::data:
                        break;
                    }
                    return name(p.points.front().vertex);
                }
                std::string start_kind(const TimingPath &p) const
                {
                    const int launch = search::Arrivals::tag(p.check.launch).clock;
                    const std::string by = launch >= 0 ? clock(launch).name : "";
                    const PathPoint &first = p.points.front();
                    switch (p.start)
                    {
                    case Fanin::Kind::launch:
                        return std::format("{} clocked by {}", register_kind(cell(first.vertex), first.rf, true), by);
                    case Fanin::Kind::source:
                    case Fanin::Kind::clock:
                        return std::format("source of clock {}", by);
                    case Fanin::Kind::start:
                    case Fanin::Kind::data:
                        break;
                    }
                    return (flat(first.vertex).is_port() ? "input port" : "internal startpoint") + clocked(by);
                }
                std::string endpoint(const TimingPath &p) const { return p.check.kind == CheckKind::output ? name(p.check.endpoint) : place(p.check.endpoint); }
                std::string end_kind(const TimingPath &p) const
                {
                    const search::Check &c = p.check;
                    const std::string by = c.clock >= 0 ? clock(c.clock).name : "";
                    const char *edge = c.clock_rf == rise ? "rising" : "falling";
                    if (c.kind == CheckKind::output)
                        return (flat(c.endpoint).is_port() ? "output port" : "internal endpoint") + clocked(by);
                    if (c.kind == CheckKind::recovery || c.kind == CheckKind::removal)
                        return std::format("{} check against {} edge{}", c.kind == CheckKind::recovery ? "recovery" : "removal", edge, by.empty() ? "" : " of clock " + by);
                    if (cell(c.endpoint)->is_clock_gate)
                        return std::format("{} clock gating check{}", edge, by.empty() ? "" : " of clock " + by);
                    return register_kind(cell(c.endpoint), c.clock_rf, false) + clocked(by);
                }
                std::string check_name(const search::Check &c) const
                {
                    switch (c.kind)
                    {
                    case CheckKind::setup:
                        return cell(c.endpoint)->is_clock_gate ? "clock gating setup time" : "library setup time";
                    case CheckKind::hold:
                        return cell(c.endpoint)->is_clock_gate ? "clock gating hold time" : "library hold time";
                    case CheckKind::recovery:
                        return "library recovery time";
                    case CheckKind::removal:
                        return "library removal time";
                    case CheckKind::output:
                        break;
                    }
                    return "output external delay";
                }

            private:
                const search::Slacks &slacks_;
                const search::ClockNetwork &network_;
                const graph::TimingGraph &graph_;
                const FlatNetlist &n_;
            };

            std::vector<Column> columns() const
            {
                std::vector<Column> out{{.title = "Point", .left = true, .min_width = 36}};
                if (s_.nets || s_.capacitance)
                    out.push_back({.title = "Fanout"});
                if (s_.capacitance)
                    out.push_back({.title = "Cap", .min_width = 7});
                if (s_.transition)
                    out.push_back({.title = "Trans", .min_width = 7});
                if (s_.derate)
                    out.push_back({.title = "Derate"});
                // A marker or transition after each number.
                out.push_back({.title = "Incr  ", .min_width = 9});
                out.push_back({.title = "Path  ", .min_width = 9});
                return out;
            }

            struct Row
            {
                std::string name;
                std::optional<std::uint32_t> fanout;
                std::optional<double> capacitance, transition;
                std::optional<double> derate;
                std::optional<double> incr;
                bool rc = false;
                std::optional<double> path;
                const char *rf = " ";
            };
            void add(Table &table, const Row &r) const
            {
                std::vector<std::string> cells{r.name};
                if (s_.nets || s_.capacitance)
                    cells.push_back(r.fanout ? std::to_string(*r.fanout) : "");
                if (s_.capacitance)
                    cells.push_back(r.capacitance ? number(*r.capacitance / capacitance_, s_.digits) : "");
                if (s_.transition)
                    cells.push_back(r.transition ? number(*r.transition * transition_ / time_, s_.digits) : "");
                if (s_.derate)
                    cells.push_back(r.derate ? number(*r.derate, s_.digits) : "");
                cells.push_back(r.incr ? value(*r.incr) + (r.rc ? " &" : "  ") : "");
                cells.push_back(r.path ? value(*r.path) + " " + r.rf : "");
                table.row(std::move(cells));
            }
            void line(Table &table, std::string name, std::optional<double> incr, double path) const
            {
                add(table, {.name = std::move(name), .incr = incr, .path = path});
            }
            void clock_line(Table &table, const Text &t, int clock, int edge, double time) const
            {
                line(table, std::format("clock {} ({} edge)", t.clock(clock).name, edge == rise ? "rise" : "fall"), time, time);
            }
            void latency_line(Table &table, bool propagated, double incr, double path) const
            {
                line(table, std::format("clock network delay ({})", propagated ? "propagated" : "ideal"), incr, path);
            }

            // Prints pins one after another. Without -input_pins only those that
            // drive: an input pin's delay goes into the next one's.
            struct Walk
            {
                const Printer &printer;
                Table &table;
                const Text &t;
                int mm;
                double start; // the clock edge's time
                double pending = 0;
                bool rc = false;
                // Delays in the next line: a derate is shown for one alone.
                int delays = 0;

                void skip(const PathPoint &p)
                {
                    delays += p.edge != graph::none;
                    pending += p.incr;
                    rc |= p.rc;
                }
                void point(const PathPoint &p, bool always)
                {
                    skip(p);
                    const Settings &s = printer.s_;
                    const bool drives = t.drives(p.vertex);
                    if (!always && !drives && !s.input_pins)
                        return;
                    const bool on_net = drives && !t.net(p.vertex).empty();
                    const auto derate = delays == 1 && p.edge != graph::none ? std::optional(p.derate) : std::nullopt;
                    Row row{.name = t.pin(p.vertex), .transition = p.slew, .derate = derate, .incr = pending, .rc = rc, .path = start + p.arrival,
                            .rf = letter(p.rf)};
                    if (on_net && !s.nets)
                    {
                        row.fanout = p.fanout;
                        row.capacitance = p.capacitance;
                    }
                    printer.add(table, row);
                    if (on_net && s.nets)
                        printer.add(table, {.name = t.net(p.vertex), .fanout = p.fanout, .capacitance = p.capacitance});
                    pending = 0;
                    rc = false;
                    delays = 0;
                }
            };

            // Whether a clock's way is printed pin by pin: not an ideal one's.
            bool expand(const search::ClockOrigin &o) const
            {
                if (s_.type != PathType::full_clock && s_.type != PathType::full_clock_expanded)
                    return false;
                return o.propagated || (s_.type == PathType::full_clock_expanded && !o.master.empty() && o.master.back().arrival != o.master.front().arrival);
            }
            void clock_way(Table &table, const Text &t, const std::vector<PathPoint> &way, const search::ClockOrigin &o, int mm, double start) const
            {
                const bool from_master = s_.type == PathType::full_clock_expanded && !o.master.empty();
                const double latency = from_master ? o.master_latency : o.latency;
                line(table, "clock source latency", latency, start + latency);
                std::vector<PathPoint> all;
                if (from_master)
                    all.assign(o.master.begin(), o.master.end());
                for (std::size_t i = from_master ? 1 : 0; i < way.size(); ++i)
                    all.push_back(way[i]);
                all.front().incr -= latency;
                Walk walk{*this, table, t, mm, start};
                for (std::size_t i = 0; i < all.size(); ++i)
                    walk.point(all[i], i == 0 || i + 1 == all.size());
            }
        };

        std::string joined(const std::vector<std::string> &names)
        {
            std::string out;
            for (const std::string &n : names)
                out += (out.empty() ? "" : " ") + n;
            return out;
        }
    }

    Result<std::string> report_timing(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        std::vector<std::string> words{"sta_report_timing"};
        words.insert(words.end(), args.begin(), args.end());
        const auto parsed = sdc::parse(spec(), words, util::UserUnits());
        if (!parsed)
            return std::unexpected(parsed.error());
        if (parsed->has("-scenarios") && parsed->list("-scenarios").empty())
            return fail("STA-RPT-001", "-scenarios is empty");
        const auto ids = model::timed_scenarios(root, parsed->list("-scenarios"));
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
        for (std::string name : parsed->list("-group"))
        {
            if (!known.contains(name))
                return fail("STA-RPT-004", std::format("-group: there is no path group {}", name));
            groups.insert(std::move(name));
        }
        if (parsed->has("-group") && groups.empty())
            return fail("STA-RPT-001", "-group is empty");

        // The worst of each scenario and group, then the worst of those in each
        // list the report has: the limits count per list.
        std::vector<Section> sections;
        for (const Scenario &scenario : scenarios)
        {
            const search::Slacks &slacks = *scenario.slacks;
            const search::ClockNetwork &network = slacks.arrivals().clocks().network();
            search::PathQuery q{.setup = s->setup && scenario.setup,
                                .hold = s->hold && scenario.hold,
                                .max_paths = s->max_paths,
                                .nworst = s->nworst,
                                .unique_pins = s->unique_pins,
                                .slack_lesser_than = s->lesser,
                                .slack_greater_than = s->greater};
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
                const std::string group = s->per_group ? slacks.group_name(p.check.group) : std::string();
                const Scenario *own = s->per_scenario ? &scenario : nullptr;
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
                if (kept.size() == s->max_paths)
                    break;
                std::vector<VertexId> way;
                for (const PathPoint &x : r.path.points)
                    way.push_back(x.vertex);
                if (per_endpoint[r.path.check.endpoint] == s->nworst || (s->unique_pins && !pins.insert(std::move(way)).second))
                    continue;
                ++per_endpoint[r.path.check.endpoint];
                kept.push_back(std::move(r));
            }
            section.paths = std::move(kept);
        }
        util::UserUnits units;
        units.set_scale(Quantity::time, time);
        units.set_scale(Quantity::capacitance, capacitance);
        const std::string given = util::join_tcl_list({args.begin(), args.end()});
        std::string out = Header{.report = "timing",
                                 .options = given,
                                 .fields = {{"Design", (*netlist)->top_name()},
                                            {"Scenario", joined(names)},
                                            {"Units", std::format("time {}, capacitance {}", units.name(Quantity::time), units.name(Quantity::capacitance))}},
                                 .date = date}
                              .text() +
                          "\n";
        if (sections.empty())
            return out + "No constrained path matches.\n";
        const Printer printer(*s, time, capacitance, (options.transition_upper_pct - options.transition_lower_pct) / 100, scenarios.size() > 1);
        // A scenario with nothing to list says so in its place.
        auto next = scenarios.begin();
        const auto empty_until = [&](const Scenario *scenario)
        {
            for (; s->per_scenario && next != scenarios.end() && &*next != scenario; ++next)
                if (std::ranges::none_of(sections, [&](const Section &x) { return x.scenario == &*next; }))
                    out += std::format("Scenario:   {}\nNo constrained path matches.\n\n\n", next->name);
        };
        for (const Section &section : sections)
        {
            empty_until(section.scenario);
            if (s->type == PathType::end || s->type == PathType::summary)
                out += printer.lines(section);
            else
                for (const Reported &r : section.paths)
                    out += printer.full(r);
        }
        empty_until(nullptr);
        return out;
    }
}
