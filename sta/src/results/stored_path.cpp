#include "results/stored_path.hpp"

#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <utility>

namespace sta::results
{
    using graph::VertexId;
    using search::Check;
    using search::CheckKind;
    using search::Fanin;
    using search::PathPoint;
    using search::PulseCheck;
    using search::PulseKind;
    using search::PulseSource;
    using search::TimingPath;

    namespace
    {
        le::StaRiseFall edge(int rf) { return rf == delaycalc::rise ? le::StaRiseFall::RISE : le::StaRiseFall::FALL; }
        int edge(le::StaRiseFall rf) { return rf == le::StaRiseFall::FALL ? delaycalc::fall : delaycalc::rise; }
        double square(double x) { return x * x; }
        // Third moments are stored as Liberty has them: as their cube root, positive for a longer
        // tail towards later. One counts against the slack for a late arrival, or for the slack with the other sign.
        double cube(double x) { return x * x * x; }
        double tail(double third, int mm) { return third == 0 ? 0 : std::cbrt(mm == delaycalc::late ? third : -third); }
        std::optional<double> some(double x) { return std::isnan(x) ? std::nullopt : std::optional(x); }

        // `gate`: a clock gate's setup or hold.
        le::StaCheckKind check_type(const Check &c, bool gate)
        {
            using T = le::StaCheckKind;
            switch (c.kind)
            {
            case CheckKind::setup:
                return gate ? T::CLOCK_GATING_SETUP : T::SETUP;
            case CheckKind::hold:
                return gate ? T::CLOCK_GATING_HOLD : T::HOLD;
            case CheckKind::recovery:
                return T::RECOVERY;
            case CheckKind::removal:
                return T::REMOVAL;
            case CheckKind::data_setup:
                return T::DATA_SETUP;
            case CheckKind::data_hold:
                return T::DATA_HOLD;
            case CheckKind::nochange_setup:
                return T::NOCHANGE_SETUP;
            case CheckKind::nochange_hold:
                return T::NOCHANGE_HOLD;
            case CheckKind::output:
            case CheckKind::unconstrained: // (never stored)
                break;
            }
            return c.mm == delaycalc::late ? T::OUTPUT_SETUP : T::OUTPUT_HOLD;
        }
        CheckKind check_kind(le::StaCheckKind type)
        {
            using T = le::StaCheckKind;
            switch (type)
            {
            case T::SETUP:
            case T::CLOCK_GATING_SETUP:
                return CheckKind::setup;
            case T::HOLD:
            case T::CLOCK_GATING_HOLD:
                return CheckKind::hold;
            case T::RECOVERY:
                return CheckKind::recovery;
            case T::REMOVAL:
                return CheckKind::removal;
            case T::DATA_SETUP:
                return CheckKind::data_setup;
            case T::DATA_HOLD:
                return CheckKind::data_hold;
            case T::NOCHANGE_SETUP:
                return CheckKind::nochange_setup;
            case T::NOCHANGE_HOLD:
                return CheckKind::nochange_hold;
            case T::OUTPUT_SETUP:
            case T::OUTPUT_HOLD:
                break;
            }
            return CheckKind::output;
        }

        search::CheckClass check_class(le::StaCheckKind type)
        {
            using C = search::CheckClass;
            using T = le::StaCheckKind;
            switch (type)
            {
            case T::CLOCK_GATING_SETUP:
            case T::CLOCK_GATING_HOLD:
                return C::clock_gating;
            case T::RECOVERY:
            case T::REMOVAL:
                return C::async;
            case T::DATA_SETUP:
            case T::DATA_HOLD:
                return C::data_to_data;
            case T::NOCHANGE_SETUP:
            case T::NOCHANGE_HOLD:
                return C::nochange;
            case T::SETUP:
            case T::HOLD:
            case T::OUTPUT_SETUP:
            case T::OUTPUT_HOLD:
                break;
            }
            return C::data;
        }

        le::StaPathStart start_type(Fanin::Kind kind)
        {
            switch (kind)
            {
            case Fanin::Kind::start:
                return le::StaPathStart::INPUT;
            case Fanin::Kind::borrow:
                return le::StaPathStart::LATCH;
            case Fanin::Kind::clock:
            case Fanin::Kind::source:
                return le::StaPathStart::CLOCK;
            case Fanin::Kind::launch:
            case Fanin::Kind::data:
                break;
            }
            return le::StaPathStart::REGISTER;
        }
        Fanin::Kind start_kind(le::StaPathStart type)
        {
            switch (type)
            {
            case le::StaPathStart::INPUT:
                return Fanin::Kind::start;
            case le::StaPathStart::LATCH:
                return Fanin::Kind::borrow;
            case le::StaPathStart::CLOCK:
                return Fanin::Kind::clock;
            case le::StaPathStart::REGISTER:
                break;
            }
            return Fanin::Kind::launch;
        }

        // The enums' values are in the same order.
        le::StaClockCheckKind kind(PulseKind k) { return static_cast<le::StaClockCheckKind>(k); }
        PulseKind kind(le::StaClockCheckKind k) { return static_cast<PulseKind>(k); }
        static_assert(static_cast<int>(le::StaClockCheckKind::HIGH_PULSE_WIDTH) == static_cast<int>(PulseKind::high) &&
                      static_cast<int>(le::StaClockCheckKind::LOW_PULSE_WIDTH) == static_cast<int>(PulseKind::low) &&
                      static_cast<int>(le::StaClockCheckKind::PERIOD) == static_cast<int>(PulseKind::period) &&
                      static_cast<int>(le::StaClockCheckKind::SKEW) == static_cast<int>(PulseKind::skew));
        le::StaClockLimit limit(PulseSource s) { return static_cast<le::StaClockLimit>(s); }
        PulseSource limit(le::StaClockLimit l) { return static_cast<PulseSource>(l); }
        static_assert(static_cast<int>(le::StaClockLimit::LIBRARY) == static_cast<int>(PulseSource::library) &&
                      static_cast<int>(le::StaClockLimit::DESIGN) == static_cast<int>(PulseSource::design) &&
                      static_cast<int>(le::StaClockLimit::CLOCK) == static_cast<int>(PulseSource::clock) &&
                      static_cast<int>(le::StaClockLimit::CELL) == static_cast<int>(PulseSource::cell) &&
                      static_cast<int>(le::StaClockLimit::PIN) == static_cast<int>(PulseSource::pin));

        // Invalid for a port.
        le::OccurrenceOf<le::PinId> pin_of(const netlist::FlatNetlist &n, netlist::Index pin)
        {
            const netlist::FlatPin &flat = n.pins()[pin];
            return flat.is_port() || !flat.pin.valid() ? le::OccurrenceOf<le::PinId>{} : n.pin_occurrence(pin);
        }

        class Writer
        {
        public:
            Writer(const report::LiveNames &names, double slew) : names_(names), n_(names.netlist()), slew_(slew) {}

            std::vector<le::StaPathStepData> points(const std::vector<PathPoint> &points) const
            {
                std::vector<le::StaPathStepData> out;
                out.reserve(points.size());
                for (const PathPoint &p : points)
                    out.push_back(point(p));
                return out;
            }
            // Invalid where it is a port, and port() where it is a pin.
            le::OccurrenceOf<le::PinId> pin(VertexId v) const
            {
                return pin_of(n_, names_.pin_index(v));
            }
            le::PortId port(VertexId v) const
            {
                const netlist::FlatPin &flat = names_.flat(v);
                return flat.is_port() ? flat.port : le::PortId{};
            }

        private:
            const report::LiveNames &names_;
            const netlist::FlatNetlist &n_;
            double slew_;

            le::StaPathStepData point(const PathPoint &p) const
            {
                const netlist::Index net = names_.flat(p.vertex).net;
                const bool drives = names_.drives(p.vertex);
                return {.name = names_.name(p.vertex),
                        .pin = pin(p.vertex),
                        .port = port(p.vertex),
                        .net = net == netlist::none ? le::OccurrenceOf<le::NetId>{} : n_.net_occurrence(net),
                        .net_name = names_.net(p.vertex),
                        .cell = names_.reference(p.vertex),
                        .rf = edge(p.rf),
                        .arrival = p.arrival,
                        .delay = p.incr,
                        .through_cell = names_.through_cell(p),
                        .derate = p.derate,
                        .arrival_sigma = std::sqrt(p.spread.variance),
                        .delay_sigma = std::sqrt(p.incr_spread.variance),
                        .crosstalk = p.crosstalk,
                        .ideal_latency = p.network_latency,
                        .parasitics = p.rc,
                        .overridden = p.overridden,
                        .slew = p.slew * slew_,
                        .capacitance = drives ? std::optional(p.capacitance) : std::nullopt,
                        .fanout = static_cast<int>(p.fanout)};
            }
        };

        // Names in a path's own numbers. A pin that is both a driver and a load is a
        // vertex for each, as in the timing graph.
        class StoredNames final : public report::PathNames
        {
        public:
            struct Vertex
            {
                std::string name, cell, net;
                bool drives;
            };
            struct Clock
            {
                std::string name;
                double period = 0;
            };
            std::vector<Vertex> vertices;
            std::vector<Clock> clocks;
            std::string path_group;
            search::CheckClass kind = search::CheckClass::data;
            bool check_overridden = false;

            std::string name(VertexId v) const override { return vertices[v].name; }
            std::string pin(VertexId v) const override
            {
                const Vertex &x = vertices[v];
                return x.cell.empty() ? x.name : x.name.substr(x.name.rfind('/') + 1);
            }
            std::string reference(VertexId v) const override { return vertices[v].cell; }
            std::string net(VertexId v) const override { return vertices[v].net; }
            bool drives(VertexId v) const override { return vertices[v].drives; }
            bool through_cell(const PathPoint &p) const override { return p.edge == cell_edge; }
            std::string clock(int c) const override { return clocks[static_cast<std::size_t>(c)].name; }
            double period(int c) const override { return clocks[static_cast<std::size_t>(c)].period; }
            std::string group(int) const override { return path_group; }
            search::CheckClass check_class(const Check &) const override { return kind; }
            bool overridden(const Check &) const override { return check_overridden; }

            // What the edges of its points are.
            static constexpr graph::EdgeId net_edge = 0, cell_edge = 1;
        };

        class Reader
        {
        public:
            Reader(const le::Root &root, StoredNames &names) : root_(root), names_(names) {}

            std::vector<PathPoint> points(const std::vector<le::StaPathStepId> &ids)
            {
                std::vector<PathPoint> out;
                out.reserve(ids.size());
                for (const le::StaPathStepId id : ids)
                {
                    const le::StaPathStepData &d = *root_.get_sta_path_step(id);
                    out.push_back({.vertex = vertex(d.name, d.cell, d.net_name, d.capacitance.has_value()),
                                   .rf = edge(d.rf),
                                   .edge = d.through_cell ? StoredNames::cell_edge : StoredNames::net_edge,
                                   .arrival = d.arrival,
                                   .incr = d.delay,
                                   .network_latency = d.ideal_latency,
                                   .derate = d.derate,
                                   .crosstalk = d.crosstalk,
                                   .spread = {square(d.arrival_sigma), 0},
                                   .incr_spread = {square(d.delay_sigma), 0},
                                   .slew = d.slew,
                                   .capacitance = d.capacitance.value_or(0),
                                   .fanout = static_cast<std::uint32_t>(d.fanout),
                                   .rc = d.parasitics,
                                   .overridden = d.overridden});
                }
                return out;
            }
            VertexId vertex(const std::string &name, const std::string &cell = {}, const std::string &net = {}, bool drives = false)
            {
                const auto [at, added] = numbers_.try_emplace({name, drives}, static_cast<VertexId>(names_.vertices.size()));
                if (added)
                    names_.vertices.push_back({name, cell, net, drives});
                return at->second;
            }
            // -1 for no name.
            int clock(const std::string &name, double period)
            {
                if (name.empty())
                    return -1;
                for (std::size_t c = 0; c < names_.clocks.size(); ++c)
                    if (names_.clocks[c].name == name)
                        return static_cast<int>(c);
                names_.clocks.push_back({name, period});
                return static_cast<int>(names_.clocks.size()) - 1;
            }

        private:
            const le::Root &root_;
            StoredNames &names_;
            std::map<std::pair<std::string, bool>, VertexId> numbers_;
        };
    }

    PathObjects to_objects(const TimingPath &path, const report::LiveNames &names, double slew, const Calculations *calculations)
    {
        const Writer w(names, slew);
        const Check &c = path.check;
        const search::Tag launch = search::Arrivals::tag(c.launch);
        const PathPoint &start = path.points.front();
        PathObjects out{.points = w.points(path.points),
                        .launch_clock = w.points(path.launch_clock),
                        .capture_clock = w.points(path.capture_clock),
                        .launch_master = w.points(path.launch_origin.master),
                        .capture_master = w.points(path.capture_origin.master)};
        if (calculations)
        {
            std::size_t before = 0;
            for (const auto *points : {&path.points, &path.launch_clock, &path.capture_clock, &path.launch_origin.master, &path.capture_origin.master})
            {
                for (std::size_t i = 0; i < points->size(); ++i)
                    if (const CalculationObjects *c = calculations->find(*points, i))
                        out.calculations.emplace_back(before + i, *c);
                before += points->size();
            }
        }
        const bool gate = names.check_class(c) == search::CheckClass::clock_gating;
        const bool input = path.start == Fanin::Kind::start;
        out.path = {.group = names.group(c.group),
                    .check = c.mm == delaycalc::late ? le::StaPathCheck::SETUP : le::StaPathCheck::HOLD,
                    .check_kind = check_type(c, gate),
                    .slack = path.slack(),
                    .graph_slack = path.slack_before,
                    .arrival = c.arrival,
                    .required = c.required,
                    .start = names.name(start.vertex),
                    .start_pin = w.pin(start.vertex),
                    .start_port = w.port(start.vertex),
                    .start_rf = edge(start.rf),
                    .start_type = start_type(path.start),
                    .end = names.name(c.endpoint),
                    .end_pin = w.pin(c.endpoint),
                    .end_port = w.port(c.endpoint),
                    .end_rf = edge(c.rf),
                    .start_clock = launch.clock < 0 ? "" : names.clock(launch.clock),
                    .start_clock_rf = edge(launch.edge),
                    .start_clock_time = c.launch_edge,
                    .start_clock_arrival = input ? path.input_reference : path.launch_clock.empty() ? 0.0 : path.launch_clock.back().arrival,
                    .end_clock = c.clock < 0 ? "" : names.clock(c.clock),
                    .end_clock_rf = edge(c.clock_edge),
                    .end_clock_period = c.clock < 0 ? 0.0 : names.period(c.clock),
                    .end_clock_arrival = c.clock_arrival,
                    .available = c.relation,
                    .by_delay_exception = c.delay.has_value(),
                    .delay_exception = c.delay.value_or(le::StaExceptionId{}),
                    .ignores_clock_latency = c.no_latency,
                    .input_delay = input ? path.input_external : 0.0,
                    .uncertainty = c.uncertainty,
                    .shared_clock_credit = c.credit,
                    .check_value = c.value,
                    .check_derate = c.derate,
                    .library_check = c.check != graph::none,
                    .check_overridden = names.overridden(c),
                    .sigmas = c.sigmas,
                    .slack_sigma = std::sqrt(c.variance()),
                    .arrival_sigma = std::sqrt(c.arrival_spread.variance),
                    .end_clock_sigma = std::sqrt(c.clock_spread.variance),
                    .check_sigma = std::sqrt(c.value_spread.variance),
                    .shared_clock_sigma = std::sqrt(c.shared_spread.variance),
                    .slack_skewness = tail(c.spread().third, delaycalc::early),
                    .arrival_skewness = tail(c.arrival_spread.third, c.mm),
                    .borrowed = c.borrowed(),
                    .latch_opens = some(c.opens),
                    .borrow_limit = some(c.borrow_limit),
                    .borrow_limit_cost = c.limited,
                    .borrowed_before = path.borrowed,
                    .against = c.against == graph::none ? "" : names.name(c.against),
                    .against_rf = edge(c.against_rf),
                    .start_clock_source_latency = path.launch_origin.latency,
                    .start_clock_propagated = path.launch_origin.propagated,
                    .start_clock_master_latency = path.launch_origin.master_latency,
                    .end_clock_source_latency = path.capture_origin.latency,
                    .end_clock_propagated = path.capture_origin.propagated,
                    .end_clock_master_latency = path.capture_origin.master_latency};
        return out;
    }

    StoredPath from_objects(const le::Root &root, le::StaPathId id)
    {
        const le::StaPathData &d = *root.get_sta_path(id);
        constexpr double none = std::numeric_limits<double>::quiet_NaN();
        auto names = std::make_shared<StoredNames>();
        names->path_group = d.group;
        names->kind = check_class(d.check_kind);
        names->check_overridden = d.check_overridden;
        Reader r(root, *names);
        StoredPath out;
        TimingPath &p = out.path;
        p.points = r.points(root.get_sta_path_steps(id));
        p.launch_clock = r.points(root.get_sta_path_start_clock_steps(id));
        p.capture_clock = r.points(root.get_sta_path_end_clock_steps(id));
        p.launch_origin = {.latency = d.start_clock_source_latency,
                           .propagated = d.start_clock_propagated,
                           .master = r.points(root.get_sta_path_start_master_steps(id)),
                           .master_latency = d.start_clock_master_latency};
        p.capture_origin = {.latency = d.end_clock_source_latency,
                            .propagated = d.end_clock_propagated,
                            .master = r.points(root.get_sta_path_end_master_steps(id)),
                            .master_latency = d.end_clock_master_latency};
        p.start = start_kind(d.start_type);
        p.input_reference = d.start_type == le::StaPathStart::INPUT ? d.start_clock_arrival : 0;
        p.input_external = d.input_delay;
        p.borrowed = d.borrowed_before;
        p.slack_before = d.graph_slack;
        // The capturing clock first: only its period is stored.
        const int capture = r.clock(d.end_clock, d.end_clock_period);
        const int launch = r.clock(d.start_clock, 0);
        p.check = {.kind = check_kind(d.check_kind),
                   .mm = d.check == le::StaPathCheck::HOLD ? delaycalc::early : delaycalc::late,
                   .endpoint = p.points.empty() ? r.vertex(d.end) : p.points.back().vertex,
                   .launch = search::Arrivals::id({.clock = launch, .edge = edge(d.start_clock_rf)}),
                   .rf = edge(d.end_rf),
                   .clock = capture,
                   .clock_edge = edge(d.end_clock_rf),
                   .against = d.against.empty() ? graph::none : r.vertex(d.against),
                   .against_rf = edge(d.against_rf),
                   .check = d.library_check ? 0 : graph::none,
                   .launch_edge = d.start_clock_time,
                   .relation = d.available,
                   .clock_arrival = d.end_clock_arrival,
                   .uncertainty = d.uncertainty,
                   .value = d.check_value,
                   .derate = d.check_derate,
                   .arrival = d.arrival,
                   .required = d.required,
                   .credit = d.shared_clock_credit,
                   .delay = d.by_delay_exception ? std::optional(d.delay_exception) : std::nullopt,
                   .no_latency = d.ignores_clock_latency,
                   .opens = d.latch_opens.value_or(none),
                   .borrow_limit = d.borrow_limit.value_or(none),
                   .limited = d.borrow_limit_cost,
                   .sigmas = d.sigmas,
                   .arrival_spread = {square(d.arrival_sigma), d.check == le::StaPathCheck::HOLD ? -cube(d.arrival_skewness) : cube(d.arrival_skewness)},
                   .clock_spread = {square(d.end_clock_sigma), 0},
                   .value_spread = {square(d.check_sigma), 0},
                   .shared_spread = {square(d.shared_clock_sigma), 0}};
        // The rest of the slack's.
        p.check.value_spread.third = -cube(d.slack_skewness) - p.check.arrival_spread.third;
        out.names = std::move(names);
        return out;
    }

    ClockCheckObjects to_objects(const search::Slacks &slacks, const PulseCheck &c, const std::shared_ptr<const report::LiveNames> &names, double slew)
    {
        const Writer w(*names, slew);
        const report::NamedPulse named = report::named(slacks, names, c, true);
        const search::PulseWays &ways = named.ways;
        // Its pin; a period's has no way to it.
        const netlist::FlatNetlist &n = names->netlist();
        const netlist::Index start = c.kind == PulseKind::skew ? c.from : c.pin;
        const bool period = c.kind == PulseKind::period;
        ClockCheckObjects out{.start_clock = w.points(ways.start),
                              .end_clock = w.points(ways.end),
                              .start_master = w.points(ways.start_origin.master),
                              .end_master = w.points(ways.end_origin.master)};
        out.check = {.group = names->group(c.clock),
                     .kind = kind(c.kind),
                     .slack = c.slack(),
                     .clock = names->clock(c.clock),
                     .clock_period = names->period(c.clock),
                     .start = named.start,
                     .start_pin = pin_of(n, start),
                     .start_port = n.pins()[start].port,
                     .start_rf = edge(period ? c.start.edge : c.start.rf),
                     .end = named.end,
                     .end_pin = pin_of(n, c.pin),
                     .end_port = n.pins()[c.pin].port,
                     .end_rf = edge(period ? c.end.edge : c.end.rf),
                     .start_clock_rf = edge(c.start.edge),
                     .end_clock_rf = edge(c.end.edge),
                     .between_edges = c.ideal,
                     .start_clock_arrival = c.opens,
                     .end_clock_arrival = c.closes,
                     .shared_clock_credit = c.credit,
                     .jitter = c.jitter,
                     .variation = c.variation,
                     .limit = c.limit,
                     .limit_from = limit(c.source),
                     .limit_cell = named.limit_cell,
                     .start_clock_source_latency = ways.start_origin.latency,
                     .start_clock_propagated = ways.start_origin.propagated,
                     .start_clock_master_latency = ways.start_origin.master_latency,
                     .end_clock_source_latency = ways.end_origin.latency,
                     .end_clock_propagated = ways.end_origin.propagated,
                     .end_clock_master_latency = ways.end_origin.master_latency};
        return out;
    }

    report::NamedPulse from_objects(const le::Root &root, le::StaClockCheckId id)
    {
        const le::StaClockCheckData &d = *root.get_sta_clock_check(id);
        auto names = std::make_shared<StoredNames>();
        names->path_group = d.group;
        Reader r(root, *names);
        const PulseKind what = kind(d.kind);
        const int point = what == PulseKind::period ? -1 : 0;
        report::NamedPulse out{.check = {.kind = what,
                                         .source = limit(d.limit_from),
                                         .clock = r.clock(d.clock, d.clock_period),
                                         .ideal = d.between_edges,
                                         .opens = d.start_clock_arrival,
                                         .closes = d.end_clock_arrival,
                                         .credit = d.shared_clock_credit,
                                         .jitter = d.jitter,
                                         .limit = d.limit,
                                         .start = {.edge = edge(d.start_clock_rf), .point = point, .rf = edge(d.start_rf)},
                                         .end = {.edge = edge(d.end_clock_rf), .point = point, .rf = edge(d.end_rf)},
                                         .variation = d.variation},
                               .start = d.start,
                               .end = d.end,
                               .limit_cell = d.limit_cell};
        out.ways = {.start = r.points(root.get_sta_clock_check_start_clock_steps(id)),
                    .end = r.points(root.get_sta_clock_check_end_clock_steps(id)),
                    .start_origin = {.latency = d.start_clock_source_latency,
                                     .propagated = d.start_clock_propagated,
                                     .master = r.points(root.get_sta_clock_check_start_master_steps(id)),
                                     .master_latency = d.start_clock_master_latency},
                    .end_origin = {.latency = d.end_clock_source_latency,
                                   .propagated = d.end_clock_propagated,
                                   .master = r.points(root.get_sta_clock_check_end_master_steps(id)),
                                   .master_latency = d.end_clock_master_latency}};
        out.names = std::move(names);
        return out;
    }
}
