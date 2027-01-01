#include "search/clock_network.hpp"

#include "sdc/waveform.hpp"
#include "util/same_bits.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>

namespace sta::search
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::fall;
        using delaycalc::late;
        using delaycalc::rise;
        using graph::EdgeId;
        using graph::VertexId;
        using netlist::Index;

        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        bool is_set(double v) { return v == v; }
        constexpr Cases no_cases{{{unset, unset}, {unset, unset}}};

        bool applies(le::StaRiseFall rf, int r) { return rf == le::StaRiseFall::BOTH || (rf == le::StaRiseFall::RISE) == (r == rise); }
        bool applies(le::StaMinMax mm, int m) { return mm == le::StaMinMax::BOTH || (mm == le::StaMinMax::MAX) == (m == late); }
        bool applies(le::StaEarlyLate el, int b) { return el == le::StaEarlyLate::BOTH || (el == le::StaEarlyLate::LATE) == (b == late); }

        // Latency settings: a value per (-early/-late, -min/-max, rise/fall),
        // the latest set winning. STA has one early and one late bound, so
        // early takes the -early -min value (and -early -max when it is
        // smaller), late the -late -max value (and -late -min when larger).
        struct Slots
        {
            double v[2][2][2] = {{{unset, unset}, {unset, unset}}, {{unset, unset}, {unset, unset}}};
            double dynamic[2][2][2] = {};

            void set(const le::StaClockLatencyData &d)
            {
                for (int bound : {early, late})
                    for (int analysis : {early, late})
                        for (int rf : {rise, fall})
                            if (applies(d.early_late, bound) && applies(d.min_max, analysis) && applies(d.rf, rf))
                            {
                                v[bound][analysis][rf] = d.value;
                                dynamic[bound][analysis][rf] = d.dynamic;
                            }
            }

            // The dynamic part of each of cases().
            Cases dynamics() const
            {
                Cases out{};
                for (int rf : {rise, fall})
                    for (int bound : {early, late})
                        if (const double x = v[bound][bound][rf], other = v[bound][1 - bound][rf]; is_set(x))
                            out[bound][rf] = dynamic[bound][is_set(other) && (bound == early ? other < x : other > x) ? 1 - bound : bound][rf];
                return out;
            }

            Cases cases() const
            {
                Cases out = no_cases;
                for (int rf : {rise, fall})
                {
                    if (const double x = v[early][early][rf]; is_set(x))
                        out[early][rf] = is_set(v[early][late][rf]) ? std::min(x, v[early][late][rf]) : x;
                    if (const double x = v[late][late][rf]; is_set(x))
                        out[late][rf] = is_set(v[late][early][rf]) ? std::max(x, v[late][early][rf]) : x;
                }
                return out;
            }
        };

        // set_propagated_clock or a network set_clock_latency on one object;
        // the later of the two decides whether delays are computed.
        struct NetworkSetting
        {
            int sequence = 0;
            const le::StaClockLatencyData *latency = nullptr; // null: set_propagated_clock
        };

        struct Sense
        {
            le::StaClockSenseKind kind{};
            const std::vector<std::string> *clocks = nullptr; // empty: every clock
        };

        bool names(const std::vector<std::string> &clocks, const std::string &name)
        {
            return clocks.empty() || std::ranges::find(clocks, name) != clocks.end();
        }

        // The Reach bits a set_sense keeps.
        Reach sense_mask(le::StaClockSenseKind kind)
        {
            using S = le::StaClockSenseKind;
            switch (kind)
            {
            case S::POSITIVE:
                return reach_positive;
            case S::NEGATIVE:
                return reach_negative;
            case S::RISE_TRIGGERED_HIGH_PULSE:
            case S::RISE_TRIGGERED_LOW_PULSE:
                return reach_bit(rise, rise) | reach_bit(rise, fall);
            case S::FALL_TRIGGERED_HIGH_PULSE:
            case S::FALL_TRIGGERED_LOW_PULSE:
                return reach_bit(fall, rise) | reach_bit(fall, fall);
            case S::STOP_PROPAGATION:
                return 0;
            }
            return 0;
        }

        // What arrives past an arc.
        Reach pass(Reach in, const delaycalc::Transitions &t)
        {
            Reach out = 0;
            for (int edge : {rise, fall})
                for (int i : {rise, fall})
                    if (in & reach_bit(edge, i))
                        for (int o : {rise, fall})
                            if (t.has[i][o])
                                out |= reach_bit(edge, o);
            return out;
        }

        // While the clock is high, or while it is low, a change of the enable changes a
        // gate's output: which of them, of the ways the other inputs let the
        // clock through. `constant` has the inputs that never change.
        ClockGate::Active gate_type(const le::liberty::Function *function, std::string_view clock, std::string_view enable,
                                    const std::function<std::optional<bool>(const std::string &)> &constant)
        {
            using A = ClockGate::Active;
            constexpr std::size_t most = 12;
            if (!function || function->variables().size() > most)
                return A::unknown;
            const int c = function->variable(clock), e = function->variable(enable);
            if (c < 0 || e < 0)
                return A::unknown;
            const std::uint64_t c_bit = std::uint64_t(1) << c, e_bit = std::uint64_t(1) << e;
            std::uint64_t fixed = 0, values = 0;
            for (std::size_t i = 0; i < function->variables().size(); ++i)
                if (const auto value = constant(function->variables()[i]))
                {
                    fixed |= std::uint64_t(1) << i;
                    values |= std::uint64_t(*value) << i;
                }
            bool matters[2] = {false, false}; // the enable, with the clock at 0, at 1
            for (std::uint64_t row = 0; row < (std::uint64_t(1) << function->variables().size()); ++row)
            {
                if ((row & (c_bit | e_bit)) || (row & fixed) != values)
                    continue;
                const bool out[2][2] = {{function->evaluate(row), function->evaluate(row | e_bit)},
                                        {function->evaluate(row | c_bit), function->evaluate(row | c_bit | e_bit)}};
                if (out[0][0] == out[1][0] && out[0][1] == out[1][1])
                    continue;
                for (int level : {0, 1})
                    matters[level] = matters[level] || out[level][0] != out[level][1];
            }
            return matters[0] == matters[1] ? A::unknown : matters[1] ? A::high : A::low;
        }
    }

    ClockEdge clock_edge(const graph::TimingGraph &graph, EdgeId id)
    {
        if (!graph.is_delay_edge(id))
            return ClockEdge::none;
        const graph::Edge &edge = graph.edges()[id];
        if (edge.kind == graph::EdgeKind::net)
            return ClockEdge::combinational;
        const netlist::FlatNetlist &n = graph.netlist();
        const le::liberty::CompiledCell *cell = n.instances()[n.pins()[graph.vertices()[edge.from].pin].instance].shape;
        if (!cell || edge.arc < 0)
            return ClockEdge::none;
        using T = le::LibertyTimingType;
        switch (const T type = cell->arcs[static_cast<std::size_t>(edge.arc)].timing_type)
        {
        case T::COMBINATIONAL:
        case T::COMBINATIONAL_RISE:
        case T::COMBINATIONAL_FALL:
            return ClockEdge::combinational;
        case T::RISING_EDGE:
        case T::FALLING_EDGE:
            return ClockEdge::sequential;
        case T::PRESET:
        case T::CLEAR:
            return ClockEdge::preset_clear;
        default:
            return delaycalc::is_three_state(type) ? ClockEdge::combinational : ClockEdge::none;
        }
    }

    delaycalc::Transitions clock_transitions(const graph::TimingGraph &graph, const graph::Edge &edge)
    {
        if (edge.kind == graph::EdgeKind::net)
        {
            delaycalc::Transitions t;
            t.has[rise][rise] = t.has[fall][fall] = true;
            return t;
        }
        const netlist::FlatNetlist &n = graph.netlist();
        const Index instance = n.pins()[graph.vertices()[edge.from].pin].instance;
        return delaycalc::transitions(n.instances()[instance].shape->arcs[static_cast<std::size_t>(edge.arc)]);
    }

    class ClockBuilder
    {
    public:
        ClockBuilder(const le::Root &root, util::MessageLog *messages, ClockNetwork &out)
            : root_(root), messages_(messages), out_(out), graph_(*out.graph_), n_(graph_.netlist()), sdc_(*out.sdc_)
        {
        }

        void run(util::Executor *executor)
        {
            mark_sinks();
            read_clocks();
            read_settings();
            const std::size_t count = out_.clocks_.size();
            out_.points_.resize(count);
            ignored_senses_.resize(count);
            auto body = [&](std::size_t begin, std::size_t end)
            {
                for (std::size_t c = begin; c < end; ++c)
                    trace(static_cast<int>(c));
            };
            if (executor)
                executor->parallel_for(count, 1, body);
            else
                body(0, count);
            index_points();
            for (std::size_t c = 0; c < count; ++c)
                for (VertexId v : ignored_senses_[c])
                    report("STA-SRC-007", util::Severity::warning,
                           std::format("set_sense on {} is ignored for clock {}: the clock doesn't arrive there with that sense", vertex_name(v),
                                       out_.clocks_[c].name));
            find_masters();
            rank_clocks();
            derive_waveforms();
            find_source_paths();
            mark_clock_paths();
            find_gates();
        }

        // Takes the last network's points and clocks where no clock gets to what differs
        // between the graphs. False when one may: out_ is then as it was.
        bool follow(const ClockNetwork &last)
        {
            if (!same_constraints(*last.sdc_))
                return false;
            const auto changes = graph::difference(*last.graph_, graph_);
            if (!changes || !out_.arcs_->same_as(*last.arcs_, *changes))
                return false;
            const auto kept = [&](VertexId v) { return v < changes->vertices; };
            // A clock goes on from its points by their edges alone. (The points are in the
            // order of their levels, which data at a gate can move.)
            if (std::ranges::any_of(changes->drivers, [&](VertexId v) { return !last.at(v).empty(); }) ||
                !std::ranges::all_of(last.points_, [&](const auto &points)
                                     { return std::ranges::all_of(points, [&](const ClockPoint &p)
                                                                  { return kept(p.vertex) && last.graph_->level(p.vertex) == graph_.level(p.vertex); }); }) ||
                !std::ranges::all_of(last.clocks_, [&](const Clock &c)
                                     { return (c.master_vertex == graph::none || kept(c.master_vertex)) && std::ranges::all_of(c.sources, kept) &&
                                              master_vertex(c.id) == c.master_vertex; }))
                return false;
            const std::size_t before = last.graph_->vertices().size(), vertices = graph_.vertices().size();
            const auto same = static_cast<std::uint32_t>(std::min<std::size_t>(changes->vertices, before));
            out_.clocks_ = last.clocks_;
            out_.ranks_ = last.ranks_;
            out_.points_ = last.points_;
            out_.at_ = last.at_;
            out_.gates_ = last.gates_;
            out_.at_offsets_ = last.at_offsets_;
            graph::refit(out_.at_offsets_, same + 1, vertices + 1, static_cast<std::uint32_t>(out_.at_.size()));
            out_.is_source_ = last.is_source_;
            graph::refit(out_.is_source_, same, vertices);
            // The way to a generated clock goes through registers too, past the points.
            bool same_paths = true;
            for (Clock &clock : out_.clocks_)
                clock.paths.clear();
            find_source_paths();
            for (std::size_t c = 0; c < out_.clocks_.size(); ++c)
                same_paths = same_paths && out_.clocks_[c].paths == last.clocks_[c].paths &&
                             std::ranges::all_of(out_.clocks_[c].paths, [&](const SourcePath &path) { return std::ranges::all_of(path.vertices, kept); });
            out_.content_ = same_paths ? last.content_ : std::make_shared<const int>(0);
            out_.followed_ = true;
            return true;
        }

    private:
        const le::Root &root_;
        util::MessageLog *messages_;
        ClockNetwork &out_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        const sdc::CompiledSdc &sdc_;
        std::vector<std::uint8_t> sink_;
        std::unordered_map<VertexId, std::vector<NetworkSetting>> pin_settings_;
        std::unordered_map<VertexId, std::vector<Sense>> senses_;
        std::vector<std::vector<VertexId>> ignored_senses_;

        void report(std::string_view id, util::Severity severity, const std::string &text)
        {
            if (messages_)
                messages_->report(id, severity, text);
        }

        std::string vertex_name(VertexId v) const { return n_.pin_name(graph_.vertices()[v].pin); }

        // Whether what decides about the clocks is the same as in `last`, and names
        // the same pins.
        bool same_constraints(const sdc::CompiledSdc &last) const
        {
            if (&sdc_ == &last)
                return true;
            using K = le::ChangeKlass;
            const auto same = [](const sdc::CompiledConstraint *a, const sdc::CompiledConstraint *b) { return a->index == b->index && a->targets == b->targets; };
            return sdc_.same_objects(last) && std::ranges::all_of(std::array{K::StaClock, K::StaClockLatency, K::StaPropagatedClock, K::StaClockSense},
                                                                  [&](K klass) { return std::ranges::equal(sdc_.of(klass), last.of(klass), same); });
        }

        // A generated clock's -source pin, or none.
        VertexId master_vertex(le::StaClockId id) const
        {
            const le::StaClockData *d = root_.get_sta_clock(id);
            if (!d || !d->generated)
                return graph::none;
            const Index pin = d->master_pin.id.valid() ? n_.pin(d->master_pin) : d->master_port.valid() ? n_.port(d->master_port) : netlist::none;
            return pin == netlist::none ? graph::none : graph_.vertex(pin, true);
        }

        // A pin's vertices: both sides of a bidirectional one.
        template <typename Fn>
        void each_vertex(Index pin, Fn fn) const
        {
            const VertexId load = graph_.vertex(pin, false), driver = graph_.vertex(pin, true);
            fn(load);
            if (driver != load)
                fn(driver);
        }

        // Register, latch and clock-gating clock pins: a check's related pin,
        // the start of a clock-to-output arc, or a pin the library calls a clock.
        void mark_sinks()
        {
            const std::size_t vertices = graph_.vertices().size();
            sink_.assign(vertices, 0);
            using T = le::LibertyTimingType;
            for (const graph::CheckArc &check : graph_.checks())
            {
                if (check.related == graph::none)
                    continue;
                switch (n_.instances()[check.instance].shape->arcs[static_cast<std::size_t>(check.arc)].timing_type)
                {
                // Data checked against data.
                case T::NON_SEQ_SETUP_RISING:
                case T::NON_SEQ_SETUP_FALLING:
                case T::NON_SEQ_HOLD_RISING:
                case T::NON_SEQ_HOLD_FALLING:
                    break;
                default:
                    sink_[check.related] = 1;
                }
            }
            for (EdgeId e = 0; e < graph_.edges().size(); ++e)
                if (clock_edge(graph_, e) == ClockEdge::sequential)
                    sink_[graph_.edges()[e].from] = 1;
            for (VertexId v = 0; v < vertices; ++v)
            {
                const netlist::FlatPin &p = n_.pins()[graph_.vertices()[v].pin];
                if (!p.is_port() && p.lib_pin >= 0 && graph_.vertices()[v].loads)
                    if (const le::liberty::CompiledCell *cell = n_.instances()[p.instance].shape; cell && cell->pins[static_cast<std::size_t>(p.lib_pin)].is_clock)
                        sink_[v] = 1;
            }
        }

        void read_clocks()
        {
            out_.is_source_.assign(graph_.vertices().size(), 0);
            std::set<std::uint32_t> lost;
            for (const sdc::CompiledConstraint *c : sdc_.of(le::ChangeKlass::StaClock))
                if (c->targets.unresolved)
                    lost.insert(c->index);
            for (const sdc::CompiledClock &c : sdc_.clocks())
            {
                if (lost.contains(c.id.index))
                    report("STA-SRC-010", util::Severity::warning,
                           std::format("clock {}: {} no longer in the design{}", c.name, c.sources.empty() ? "its source is" : "some of its sources are",
                                       c.sources.empty() ? ", so it goes nowhere" : ""));
                Clock clock;
                clock.name = c.name;
                clock.id = c.id;
                clock.generated = c.generated;
                clock.valid = !c.generated; // until its master is found
                clock.transition = no_cases;
                for (Index pin : c.sources)
                {
                    const VertexId v = graph_.vertex(pin, true);
                    clock.sources.push_back(v);
                    out_.is_source_[v] = 1;
                    if (const auto x = out_.arcs_->value(v))
                        report("STA-SRC-012", util::Severity::warning,
                               std::format("clock {} doesn't start at {}: case analysis or a tie cell makes the pin a constant {}", c.name, n_.pin_name(pin),
                                           *x ? 1 : 0));
                }
                if (!c.generated)
                {
                    clock.period = c.period;
                    clock.waveform = c.waveform.size() >= 2 ? c.waveform : std::vector<double>{0.0, c.period / 2};
                }
                else if (const le::StaClockData *d = root_.get_sta_clock(c.id))
                {
                    clock.combinational = d->combinational;
                    clock.master_vertex = master_vertex(c.id);
                }
                out_.clocks_.push_back(std::move(clock));
            }
        }

        // Calls fn(constraint, data) for each constraint object of a class, in
        // sequence order.
        template <typename Get, typename Fn>
        void each(le::ChangeKlass klass, Get get, Fn fn) const
        {
            for (const sdc::CompiledConstraint *c : sdc_.of(klass))
                if (const auto *d = get(c->index, c->generation))
                    fn(*c, *d);
        }

        void read_settings()
        {
            std::map<std::string, std::vector<NetworkSetting>, std::less<>> clock_settings;
            std::map<std::string, Slots, std::less<>> clock_source;
            // Source latencies on pins, in order: the clocks they apply to.
            std::unordered_map<VertexId, std::vector<const le::StaClockLatencyData *>> pin_source;

            each(le::ChangeKlass::StaClockLatency, [&](auto i, auto g) { return root_.get_sta_clock_latency(le::StaClockLatencyId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaClockLatencyData &d)
                 {
                     for (const std::string &name : d.clocks)
                         if (d.source_latency)
                             clock_source[name].set(d);
                         else
                             clock_settings[name].push_back({c.sequence, &d});
                     for (Index pin : c.targets.pins)
                         if (d.source_latency)
                         {
                             const VertexId v = graph_.vertex(pin, true);
                             if (out_.is_source_[v])
                                 pin_source[v].push_back(&d);
                             else
                                 report("STA-SRC-009", util::Severity::warning,
                                        std::format("set_clock_latency -source on {} is ignored: no clock is defined there", n_.pin_name(pin)));
                         }
                         else
                             each_vertex(pin, [&](VertexId v) { pin_settings_[v].push_back({c.sequence, &d}); });
                 });
            each(le::ChangeKlass::StaPropagatedClock, [&](auto i, auto g) { return root_.get_sta_propagated_clock(le::StaPropagatedClockId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaPropagatedClockData &d)
                 {
                     for (const std::string &name : d.clocks)
                         clock_settings[name].push_back({c.sequence, nullptr});
                     for (Index pin : c.targets.pins)
                         each_vertex(pin, [&](VertexId v) { pin_settings_[v].push_back({c.sequence, nullptr}); });
                 });
            for (auto &[v, settings] : pin_settings_)
                std::ranges::stable_sort(settings, {}, &NetworkSetting::sequence);
            each(le::ChangeKlass::StaClockSense, [&](auto i, auto g) { return root_.get_sta_clock_sense(le::StaClockSenseId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaClockSenseData &d)
                 {
                     if (d.data)
                         return; // data arrivals' (search::Arrivals)
                     for (Index pin : c.targets.pins)
                         each_vertex(pin, [&](VertexId v) { senses_[v].push_back({d.sense, &d.clocks}); });
                 });

            for (Clock &clock : out_.clocks_)
            {
                Slots network;
                if (auto it = clock_settings.find(clock.name); it != clock_settings.end())
                {
                    std::ranges::stable_sort(it->second, {}, &NetworkSetting::sequence);
                    for (const NetworkSetting &s : it->second)
                    {
                        clock.propagated = !s.latency;
                        if (s.latency)
                            network.set(*s.latency);
                    }
                }
                clock.network_latency = network.cases();
                for (auto &mm : clock.network_latency)
                    for (double &x : mm)
                        if (!is_set(x))
                            x = 0;
                Slots source;
                if (auto it = clock_source.find(clock.name); it != clock_source.end())
                    source = it->second;
                for (VertexId v : clock.sources)
                {
                    Slots here = source;
                    if (auto it = pin_source.find(v); it != pin_source.end())
                        for (const le::StaClockLatencyData *d : it->second)
                            if (names(d->for_clocks, clock.name))
                                here.set(*d);
                    clock.source_latency.push_back(here.cases());
                    clock.source_dynamic.push_back(here.dynamics());
                }
                if (clock.sources.empty())
                {
                    clock.source_latency.push_back(source.cases());
                    clock.source_dynamic.push_back(source.dynamics());
                }
            }
            each(le::ChangeKlass::StaClockTransition, [&](auto i, auto g) { return root_.get_sta_clock_transition(le::StaClockTransitionId{i, g}); },
                 [&](const sdc::CompiledConstraint &, const le::StaClockTransitionData &d)
                 {
                     for (Clock &clock : out_.clocks_)
                         if (std::ranges::find(d.clocks, clock.name) != d.clocks.end())
                             for (int mm : {early, late})
                                 for (int rf : {rise, fall})
                                     if (applies(d.min_max, mm) && applies(d.rf, rf))
                                         clock.transition[mm][rf] = d.value;
                 });
        }

        const Sense *sense(VertexId v, const std::string &clock) const
        {
            const Sense *found = nullptr;
            if (auto it = senses_.find(v); it != senses_.end())
                for (const Sense &s : it->second)
                    if (names(*s.clocks, clock))
                        found = &s;
            return found;
        }

        // Settings on a point's own pin, once everything before it is merged.
        void settle(ClockPoint &p, const Clock &clock) const
        {
            auto it = pin_settings_.find(p.vertex);
            if (it == pin_settings_.end())
                return;
            Slots slots;
            bool ideal = false;
            for (const NetworkSetting &s : it->second)
            {
                if (s.latency && !names(s.latency->for_clocks, clock.name))
                    continue;
                p.propagated = !s.latency;
                ideal = s.latency != nullptr;
                if (s.latency)
                    slots.set(*s.latency);
            }
            p.restart = ideal;
            const Cases set = slots.cases();
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    if (is_set(set[mm][rf]))
                        p.latency[mm][rf] = set[mm][rf];
        }

        // One clock from its sources through combinational edges, in level
        // order: every edge into a vertex comes from a lower level, so a
        // vertex is complete when it is taken.
        void trace(int c)
        {
            const Clock &clock = out_.clocks_[static_cast<std::size_t>(c)];
            std::vector<ClockPoint> &points = out_.points_[static_cast<std::size_t>(c)];
            std::unordered_map<VertexId, std::size_t> index;
            using Item = std::pair<std::uint32_t, VertexId>;
            std::priority_queue<Item, std::vector<Item>, std::greater<>> queue;
            std::vector<ClockPoint> open;
            for (VertexId v : clock.sources)
            {
                if (!index.try_emplace(v, open.size()).second)
                    continue;
                ClockPoint p;
                p.vertex = v;
                p.reach = 0;
                for (int rf : {rise, fall})
                    if (out_.arcs_->makes(v, rf))
                        p.reach |= reach_bit(rf, rf);
                if (!p.reach)
                    continue; // constant (STA-SRC-012)
                p.source = true;
                p.sink = sink_[v];
                p.propagated = clock.propagated;
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        p.latency[mm][rf] = clock.network_latency[mm][rf];
                open.push_back(p);
                queue.push({graph_.level(v), v});
            }
            while (!queue.empty())
            {
                const VertexId u = queue.top().second;
                queue.pop();
                ClockPoint p = open[index.at(u)];
                if (const Sense *s = sense(u, clock.name))
                {
                    if (s->kind == le::StaClockSenseKind::STOP_PROPAGATION)
                        continue; // it doesn't get to the pin at all
                    if (const Reach kept = p.reach & sense_mask(s->kind))
                        p.reach = kept;
                    else
                        ignored_senses_[static_cast<std::size_t>(c)].push_back(u);
                }
                settle(p, clock);
                points.push_back(p);
                graph_.for_each_out(u,
                                    [&](EdgeId e)
                                    {
                                        const graph::Edge &edge = graph_.edges()[e];
                                        // A clock stops where another (or itself) is defined.
                                        if (out_.is_source_[edge.to] || out_.edge_kind(e) != ClockEdge::combinational)
                                            return;
                                        const Reach reach = pass(p.reach, out_.transitions(e));
                                        if (!reach)
                                            return;
                                        auto [it, added] = index.try_emplace(edge.to, open.size());
                                        if (added)
                                        {
                                            ClockPoint next = p;
                                            next.vertex = edge.to;
                                            next.reach = reach;
                                            next.source = next.restart = false;
                                            next.sink = sink_[edge.to];
                                            open.push_back(next);
                                            queue.push({graph_.level(edge.to), edge.to});
                                            return;
                                        }
                                        ClockPoint &next = open[it->second];
                                        next.reach |= reach;
                                        next.propagated = next.propagated || p.propagated;
                                        for (int rf : {rise, fall})
                                        {
                                            next.latency[early][rf] = std::min(next.latency[early][rf], p.latency[early][rf]);
                                            next.latency[late][rf] = std::max(next.latency[late][rf], p.latency[late][rf]);
                                        }
                                    });
            }
        }

        void index_points()
        {
            const std::size_t vertices = graph_.vertices().size();
            out_.at_offsets_.assign(vertices + 1, 0);
            for (const auto &points : out_.points_)
                for (const ClockPoint &p : points)
                    ++out_.at_offsets_[p.vertex + 1];
            for (std::size_t v = 0; v < vertices; ++v)
                out_.at_offsets_[v + 1] += out_.at_offsets_[v];
            out_.at_.resize(out_.at_offsets_[vertices]);
            std::vector<std::uint32_t> next(out_.at_offsets_.begin(), out_.at_offsets_.end() - 1);
            for (std::size_t c = 0; c < out_.points_.size(); ++c)
                for (std::size_t i = 0; i < out_.points_[c].size(); ++i)
                    out_.at_[next[out_.points_[c][i].vertex]++] = {static_cast<int>(c), static_cast<int>(i)};
        }

        // Each generated clock's master: -master_clock, else the clock that
        // reaches its -source pin (an error when several do).
        void find_masters()
        {
            for (std::size_t g = 0; g < out_.clocks_.size(); ++g)
            {
                Clock &clock = out_.clocks_[g];
                if (!clock.generated)
                    continue;
                const std::string &named = sdc_.clocks()[g].master;
                if (!named.empty())
                {
                    clock.master = out_.clock(named);
                    if (clock.master < 0)
                        report("STA-SRC-001", util::Severity::error, std::format("generated clock {} has no waveform: there is no clock {}", clock.name, named));
                    continue;
                }
                if (clock.master_vertex == graph::none)
                {
                    report("STA-SRC-001", util::Severity::error,
                           std::format("generated clock {} has no waveform: its -source pin isn't in the design", clock.name));
                    continue;
                }
                std::vector<int> found;
                for (const ClockNetwork::At &at : out_.at(clock.master_vertex))
                    if (at.clock != static_cast<int>(g))
                        found.push_back(at.clock);
                if (found.empty())
                {
                    report("STA-SRC-001", util::Severity::error,
                           std::format("generated clock {} has no waveform: no clock reaches its -source pin {}", clock.name, vertex_name(clock.master_vertex)));
                    continue;
                }
                if (found.size() > 1)
                {
                    std::string names;
                    for (int c : found)
                        names += (names.empty() ? "" : ", ") + out_.clocks_[static_cast<std::size_t>(c)].name;
                    report("STA-SRC-003", util::Severity::error,
                           std::format("generated clock {} has no waveform: several clocks ({}) reach its -source pin {}. Choose its master with -master_clock",
                                       clock.name, names, vertex_name(clock.master_vertex)));
                    continue;
                }
                clock.master = found.front();
            }
        }

        // Orders clocks after their masters. Each has at most one, so the
        // masters of a clock are a chain, which ends at a clock with none or
        // comes back to itself: a cycle.
        void rank_clocks()
        {
            const std::size_t count = out_.clocks_.size();
            enum : std::uint8_t { fresh, open, done };
            std::vector<std::uint8_t> state(count, fresh);
            std::vector<int> rank(count, -1); // -1: no waveform
            for (std::size_t start = 0; start < count; ++start)
            {
                std::vector<int> chain;
                int c = static_cast<int>(start);
                while (c >= 0 && state[static_cast<std::size_t>(c)] == fresh)
                {
                    state[static_cast<std::size_t>(c)] = open;
                    chain.push_back(c);
                    c = out_.clocks_[static_cast<std::size_t>(c)].master;
                }
                std::size_t keep = chain.size();
                if (c >= 0 && state[static_cast<std::size_t>(c)] == open)
                {
                    keep = static_cast<std::size_t>(std::ranges::find(chain, c) - chain.begin());
                    std::string cycle;
                    for (std::size_t i = keep; i < chain.size(); ++i)
                        cycle += out_.clocks_[static_cast<std::size_t>(chain[i])].name + " <- ";
                    report("STA-SRC-002", util::Severity::error,
                           std::format("generated clocks are each other's masters, so none has a waveform: {}{}", cycle,
                                       out_.clocks_[static_cast<std::size_t>(c)].name));
                    for (std::size_t i = keep; i < chain.size(); ++i)
                        state[static_cast<std::size_t>(chain[i])] = done;
                }
                for (std::size_t i = keep; i-- > 0;)
                {
                    const std::size_t at = static_cast<std::size_t>(chain[i]);
                    const Clock &clock = out_.clocks_[at];
                    if (!clock.generated)
                        rank[at] = 0;
                    else if (clock.master >= 0)
                    {
                        const int before = rank[static_cast<std::size_t>(clock.master)];
                        rank[at] = before < 0 ? -1 : before + 1;
                        if (before < 0)
                            report("STA-SRC-001", util::Severity::error,
                                   std::format("generated clock {} has no waveform: its master {} has none", clock.name,
                                               out_.clocks_[static_cast<std::size_t>(clock.master)].name));
                    }
                    state[at] = done;
                }
            }
            for (std::size_t c = 0; c < count; ++c)
                if (rank[c] >= 0)
                {
                    if (out_.ranks_.size() <= static_cast<std::size_t>(rank[c]))
                        out_.ranks_.resize(static_cast<std::size_t>(rank[c]) + 1);
                    out_.ranks_[static_cast<std::size_t>(rank[c])].push_back(static_cast<int>(c));
                }
        }

        void derive_waveforms()
        {
            for (std::vector<int> &rank : out_.ranks_)
                std::erase_if(rank,
                              [&](int c)
                              {
                                  Clock &clock = out_.clocks_[static_cast<std::size_t>(c)];
                                  if (!clock.generated)
                                      return false;
                                  const Clock &master = out_.clocks_[static_cast<std::size_t>(clock.master)];
                                  le::StaClockData d = *root_.get_sta_clock(clock.id);
                                  clock.valid = master.valid && sdc::derive_waveform(d, master.period, master.waveform) &&
                                                sdc::valid_waveform(d.period, d.waveform);
                                  if (!clock.valid)
                                  {
                                      report(master.valid ? "STA-SRC-008" : "STA-SRC-001", util::Severity::error,
                                             master.valid ? std::format("generated clock {} has no waveform: its options give edges that don't increase "
                                                                        "within one period of its master {}",
                                                                        clock.name, master.name)
                                                          : std::format("generated clock {} has no waveform: its master {} has none", clock.name, master.name));
                                      return true;
                                  }
                                  clock.period = d.period;
                                  clock.waveform = d.waveform;
                                  clock.shifted = master.shifted || std::ranges::any_of(d.edge_shift, [](double s) { return s != 0; });
                                  return false;
                              });
        }

        // The master's edges (bit 0 rise, 1 fall) that happen when the
        // generated clock's `edge` does; both when neither does (a multiplied
        // or shifted clock).
        static unsigned launching_edges(const Clock &clock, const Clock &master, int edge)
        {
            unsigned out = 0;
            const double t = clock.waveform[static_cast<std::size_t>(edge)];
            for (std::size_t i = 0; i < master.waveform.size(); ++i)
            {
                const double periods = (t - master.waveform[i]) / master.period;
                if (std::abs(periods - std::round(periods)) < 1e-6)
                    out |= 1u << (i % 2);
            }
            return out ? out : 0b11u;
        }

        void find_source_paths()
        {
            for (const std::vector<int> &rank : out_.ranks_)
                for (int c : rank)
                    if (Clock &clock = out_.clocks_[static_cast<std::size_t>(c)]; clock.generated)
                        find_source_paths(clock);
        }

        void find_source_paths(Clock &clock)
        {
            const Clock &master = out_.clocks_[static_cast<std::size_t>(clock.master)];
            const int at = clock.master_vertex == graph::none ? -1 : out_.point(clock.master, clock.master_vertex);
            clock.paths.resize(clock.sources.size());
            if (at < 0)
            {
                report("STA-SRC-004", util::Severity::warning,
                       std::format("generated clock {}: its master {} doesn't reach its -source pin{}; its source latency is 0 unless set", clock.name,
                                   master.name, clock.master_vertex == graph::none ? std::string() : " " + vertex_name(clock.master_vertex)));
                return;
            }
            bool mismatch = false;
            for (std::size_t k = 0; k < clock.sources.size(); ++k)
            {
                SourcePath &path = clock.paths[k];
                Reach arriving = trace_source_path(clock, master, clock.sources[k], path);
                const bool found = !path.vertices.empty();
                if (!found)
                {
                    arriving = out_.points_[static_cast<std::size_t>(clock.master)][static_cast<std::size_t>(at)].reach;
                    report("STA-SRC-005", util::Severity::info,
                           std::format("generated clock {}: no path of cells from its -source pin {} to {}; its source latency is its master's arrival at the "
                                       "-source pin",
                                       clock.name, vertex_name(clock.master_vertex), vertex_name(clock.sources[k])));
                }
                for (int edge : {rise, fall})
                {
                    const unsigned kinds = launching_edges(clock, master, edge);
                    Reach by_edge = 0;
                    for (int m : {rise, fall})
                        if (kinds & (1u << m))
                            by_edge |= reach_bit(m, rise) | reach_bit(m, fall);
                    // With no path, whatever transition the -source pin makes.
                    const Reach by_transition = found ? reach_bit(rise, edge) | reach_bit(fall, edge) : Reach(0b1111);
                    path.launch[edge] = arriving & by_edge & by_transition;
                    if (!path.launch[edge])
                    {
                        mismatch = mismatch || found;
                        path.launch[edge] = arriving & by_transition ? arriving & by_transition : arriving;
                    }
                }
            }
            if (mismatch)
                report("STA-SRC-006", util::Severity::warning,
                       std::format("generated clock {}: its edges aren't those its logic makes from its master {}; its source latency uses the edges that "
                                   "arrive (check -divide_by, -edges and -invert)",
                                   clock.name, master.name));
        }

        // The vertices between the master's -source pin and one of the
        // generated clock's sources, and what arrives there.
        Reach trace_source_path(const Clock &clock, const Clock &master, VertexId to, SourcePath &path)
        {
            const VertexId from = clock.master_vertex;
            auto passes = [&](EdgeId e)
            {
                const ClockEdge kind = out_.edge_kind(e);
                return kind == ClockEdge::combinational || (kind == ClockEdge::sequential && !clock.combinational);
            };
            // Back from the source: not through other clocks' sources.
            struct Seen
            {
                Reach direct = 0;     // through combinational cells only
                Reach registered = 0; // through at least one register
            };
            std::unordered_map<VertexId, Seen> seen{{to, {}}};
            std::vector<VertexId> stack{to};
            while (!stack.empty())
            {
                const VertexId v = stack.back();
                stack.pop_back();
                if (v == from)
                    continue;
                graph_.for_each_in(v,
                                   [&](EdgeId e)
                                   {
                                       const VertexId u = graph_.edges()[e].from;
                                       if (passes(e) && (u == from || !out_.is_source_[u]) && seen.try_emplace(u).second)
                                           stack.push_back(u);
                                   });
            }
            if (!seen.contains(from))
                return 0;
            std::vector<VertexId> order;
            for (const auto &[v, s] : seen)
                order.push_back(v);
            std::ranges::sort(order, {}, [&](VertexId v) { return std::pair{graph_.level(v), v}; });
            // Forward from the -source pin.
            const int m = clock.master;
            for (VertexId v : order)
            {
                Seen &s = seen.at(v);
                const int at = out_.point(m, v);
                const Reach here = at < 0 ? Reach(0) : out_.points_[static_cast<std::size_t>(m)][static_cast<std::size_t>(at)].reach;
                if (v == from)
                    s.direct = here;
                else
                    graph_.for_each_in(v,
                                       [&](EdgeId e)
                                       {
                                           const graph::Edge &edge = graph_.edges()[e];
                                           auto it = seen.find(edge.from);
                                           if (it == seen.end() || !passes(e))
                                               return;
                                           const auto t = out_.transitions(e);
                                           if (out_.edge_kind(e) == ClockEdge::sequential)
                                               s.registered |= pass(it->second.direct | it->second.registered, t);
                                           else
                                           {
                                               s.direct |= pass(it->second.direct, t);
                                               s.registered |= pass(it->second.registered, t);
                                           }
                                       });
                // set_sense on the master's network counts here too.
                if (v != from && v != to)
                    s.direct &= here;
                if (s.direct | s.registered)
                    path.vertices.push_back(v);
            }
            const Seen &end = seen.at(to);
            if (!(end.direct | end.registered))
            {
                path.vertices.clear();
                return 0;
            }
            // A slower clock comes from a register; any other from
            // combinational cells, when there is such a path.
            const bool slower = clock.period > master.period * (1 + 1e-6);
            path.through_register = slower ? end.registered != 0 : end.direct == 0;
            return path.through_register ? end.registered : end.direct;
        }

        // Backwards from the sinks and the generated clocks: what else a clock
        // reaches, it reaches as data.
        void mark_clock_paths()
        {
            std::vector<std::uint8_t> feeds(graph_.vertices().size(), 0);
            std::vector<std::uint8_t> generated(graph_.vertices().size(), 0);
            for (const Clock &clock : out_.clocks_)
                if (clock.generated)
                {
                    for (VertexId v : clock.sources)
                        generated[v] = 1;
                    if (clock.master_vertex != graph::none)
                        feeds[clock.master_vertex] = 1;
                }
            for (std::size_t c = 0; c < out_.points_.size(); ++c)
            {
                auto &points = out_.points_[c];
                for (std::size_t i = points.size(); i-- > 0;)
                {
                    ClockPoint &p = points[i];
                    p.clock_path = p.sink || feeds[p.vertex];
                    if (!p.clock_path)
                        graph_.for_each_out(p.vertex,
                                            [&](EdgeId e)
                                            {
                                                if (p.clock_path || out_.edge_kind(e) != ClockEdge::combinational)
                                                    return;
                                                const VertexId to = graph_.edges()[e].to;
                                                const int next = out_.point(static_cast<int>(c), to);
                                                p.clock_path = out_.is_source_[to] ? generated[to] != 0
                                                                                   : next >= 0 && points[static_cast<std::size_t>(next)].clock_path;
                                            });
                }
            }
        }

        void find_gates()
        {
            std::set<std::tuple<VertexId, VertexId, VertexId>> seen;
            for (std::size_t c = 0; c < out_.points_.size(); ++c)
                for (const ClockPoint &p : out_.points_[c])
                {
                    const netlist::FlatPin &pin = n_.pins()[graph_.vertices()[p.vertex].pin];
                    if (!p.clock_path || pin.is_port())
                        continue;
                    const le::liberty::CompiledCell *cell = n_.instances()[pin.instance].shape;
                    if (!cell || cell->is_clock_gate)
                        continue;
                    graph_.for_each_out(p.vertex,
                                        [&](EdgeId e)
                                        {
                                            const graph::Edge &edge = graph_.edges()[e];
                                            if (edge.kind != graph::EdgeKind::cell || out_.edge_kind(e) != ClockEdge::combinational)
                                                return;
                                            const int next = out_.point(static_cast<int>(c), edge.to);
                                            if (next < 0 || !out_.points_[c][static_cast<std::size_t>(next)].clock_path)
                                                return;
                                            graph_.for_each_in(edge.to, [&](EdgeId in) { add_gate(pin, *cell, p.vertex, in, seen); });
                                        });
                }
            std::ranges::sort(out_.gates_, {}, [](const ClockGate &g) { return std::tuple(g.enable_pin, g.clock_pin, g.output); });
        }

        void add_gate(const netlist::FlatPin &clock_pin, const le::liberty::CompiledCell &cell, VertexId clock, EdgeId in,
                      std::set<std::tuple<VertexId, VertexId, VertexId>> &seen)
        {
            const graph::Edge &edge = graph_.edges()[in];
            if (edge.kind != graph::EdgeKind::cell || out_.edge_kind(in) != ClockEdge::combinational || !out_.at(edge.from).empty() ||
                !seen.emplace(clock, edge.from, edge.to).second)
                return;
            const netlist::FlatPin &output = n_.pins()[graph_.vertices()[edge.to].pin];
            const netlist::FlatPin &enable = n_.pins()[graph_.vertices()[edge.from].pin];
            const le::liberty::Function *function = output.lib_pin >= 0 ? cell.pins[static_cast<std::size_t>(output.lib_pin)].function.get() : nullptr;
            const auto constant = [&](const std::string &name) -> std::optional<bool>
            {
                const netlist::FlatInstance &instance = n_.instances()[clock_pin.instance];
                for (netlist::Index p = instance.first_pin; p < instance.first_pin + instance.pin_count; ++p)
                    if (n_.pins()[p].name == name)
                        return out_.arcs_->value(graph_.vertex(p, false));
                return std::nullopt;
            };
            out_.gates_.push_back({clock_pin.instance, clock, edge.from, edge.to, gate_type(function, clock_pin.name, enable.name, constant)});
        }
    };

    ClockEdge ClockNetwork::edge_kind(graph::EdgeId edge) const { return arcs_->disabled(edge) ? ClockEdge::none : clock_edge(*graph_, edge); }

    delaycalc::Transitions ClockNetwork::transitions(graph::EdgeId edge) const
    {
        delaycalc::Transitions t = clock_transitions(*graph_, graph_->edges()[edge]);
        for (int i : {rise, fall})
            for (int o : {rise, fall})
                t.has[i][o] = t.has[i][o] && (arcs_->passes(edge) & pass_bit(i, o));
        return t;
    }

    std::shared_ptr<const ClockNetwork> ClockNetwork::build(const le::Root &root, std::shared_ptr<const sdc::CompiledSdc> sdc, ModeGraph mode,
                                                            util::Executor *executor, util::MessageLog *messages, const ClockNetwork *previous)
    {
        auto out = std::make_shared<ClockNetwork>();
        out->graph_ = std::move(mode.graph);
        out->arcs_ = std::move(mode.arcs);
        out->sdc_ = std::move(sdc);
        if (previous && ClockBuilder(root, messages, *out).follow(*previous))
            return out;
        ClockBuilder(root, messages, *out).run(executor);
        out->content_ = previous && out->equal(*previous) ? previous->content_ : std::make_shared<const int>(0);
        return out;
    }

    bool ClockNetwork::equal(const ClockNetwork &other) const
    {
        // Values not set are NaN.
        const auto cases = [](const Cases &a, const Cases &b)
        {
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    if (!util::same_bits(a[mm][rf], b[mm][rf]))
                        return false;
            return true;
        };
        const auto same = [&](const Clock &a, const Clock &b)
        {
            return a.name == b.name && a.id == b.id && a.valid == b.valid && a.period == b.period && a.waveform == b.waveform && a.generated == b.generated &&
                   a.combinational == b.combinational && a.shifted == b.shifted && a.master == b.master && a.master_vertex == b.master_vertex &&
                   a.sources == b.sources && a.paths == b.paths && a.propagated == b.propagated && std::ranges::equal(a.source_latency, b.source_latency, cases) &&
                   std::ranges::equal(a.source_dynamic, b.source_dynamic, cases) && cases(a.network_latency, b.network_latency) && cases(a.transition, b.transition);
        };
        if (!std::ranges::equal(clocks_, other.clocks_, same) || ranks_ != other.ranks_ || points_ != other.points_ || gates_ != other.gates_)
            return false;
        if (graph_ == other.graph_ && arcs_ == other.arcs_)
            return true;
        const auto changes = graph::difference(*other.graph_, *graph_);
        if (!changes || !arcs_->same_as(*other.arcs_, *changes))
            return false;
        // What has the same number in both has to be the same. (The rest follows from the points.)
        const auto kept = [&](VertexId v) { return v == graph::none || v < changes->vertices; };
        return std::ranges::all_of(points_, [&](const auto &points) { return std::ranges::all_of(points, kept, &ClockPoint::vertex); }) &&
               std::ranges::all_of(clocks_,
                                   [&](const Clock &c)
                                   {
                                       return kept(c.master_vertex) && std::ranges::all_of(c.sources, kept) &&
                                              std::ranges::all_of(c.paths, [&](const SourcePath &path) { return std::ranges::all_of(path.vertices, kept); });
                                   });
    }

    int ClockNetwork::clock(std::string_view name) const
    {
        for (std::size_t i = 0; i < clocks_.size(); ++i)
            if (clocks_[i].name == name)
                return static_cast<int>(i);
        return -1;
    }

    int ClockNetwork::point(int clock, graph::VertexId v) const
    {
        const auto here = at(v);
        const auto it = std::ranges::lower_bound(here, clock, {}, &At::clock);
        return it != here.end() && it->clock == clock ? it->point : -1;
    }

    std::vector<delaycalc::IdealSlew> ClockNetwork::ideal_slews() const
    {
        std::vector<delaycalc::IdealSlew> out;
        for (VertexId v = 0; v + 1 < at_offsets_.size(); ++v)
        {
            Cases worst = no_cases;
            bool ideal = false, propagated = false, zero[2][2] = {};
            for (const At &a : at(v))
            {
                const Clock &clock = clocks_[static_cast<std::size_t>(a.clock)];
                const ClockPoint &p = points_[static_cast<std::size_t>(a.clock)][static_cast<std::size_t>(a.point)];
                if (!clock.valid || !p.clock_path)
                    continue;
                ideal = true;
                propagated = propagated || p.propagated;
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                    {
                        const double t = p.sink ? clock.transition[mm][rf] : unset;
                        if (!is_set(t))
                            zero[mm][rf] = true;
                        else if (double &w = worst[mm][rf]; !is_set(w))
                            w = t;
                        else
                            w = mm == late ? std::max(w, t) : std::min(w, t);
                    }
            }
            if (!ideal || propagated)
                continue;
            delaycalc::IdealSlew slew{v, {}};
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    // A clock without a transition set has 0 beside one with it.
                    slew.transition[mm][rf] = is_set(worst[mm][rf]) && zero[mm][rf] && mm == early ? 0.0 : worst[mm][rf];
            out.push_back(slew);
        }
        return out;
    }
}
