#include "search/arrivals.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <set>
#include <span>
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

        bool applies(le::StaRiseFall rf, int r) { return rf == le::StaRiseFall::BOTH || (rf == le::StaRiseFall::RISE) == (r == rise); }
        bool applies(le::StaMinMax mm, int m) { return mm == le::StaMinMax::BOTH || (mm == le::StaMinMax::MAX) == (m == late); }

        void merge(double &into, double value, int mm)
        {
            if (!is_set(value))
                return;
            into = !is_set(into) ? value : mm == late ? std::max(into, value) : std::min(into, value);
        }

        template <typename Fn>
        void each_vertex(const graph::TimingGraph &graph, Index pin, Fn fn)
        {
            const VertexId load = graph.vertex(pin, false), driver = graph.vertex(pin, true);
            fn(load);
            if (driver != load)
                fn(driver);
        }

        // A vertex's arrivals while they are gathered: a tag is added with
        // its first value.
        class Gather
        {
        public:
            explicit Gather(std::vector<Arrival> &out) : out_(out) {}

            void operator()(TagId tag, int mm, int rf, double value)
            {
                if (!is_set(value))
                    return;
                auto it = std::ranges::find(out_, tag, &Arrival::tag);
                if (it == out_.end())
                    it = out_.insert(it, Arrival{tag, {{unset, unset}, {unset, unset}}});
                merge(it->v[mm][rf], value, mm);
            }

        private:
            std::vector<Arrival> &out_;
        };
    }

    static bool has_reference(const le::StaIoDelayData &d) { return d.reference_pin.id.valid() || !d.reference_object.empty(); }

    std::string io_delay_name(const le::StaIoDelayData &d)
    {
        std::string out = std::format("the {} delay on ", d.output ? "output" : "input");
        for (std::size_t i = 0; i < d.objects.size() && i < 5; ++i)
            out += (i ? ", " : "") + d.objects[i];
        return d.objects.size() > 5 ? out + ", ..." : out;
    }

    Result<int> io_clock(const ClockNetwork &network, const le::StaIoDelayData &d)
    {
        if (d.clock.empty())
        {
            if (has_reference(d))
                return fail("STA-SRC-015", std::format("{} is relative to {}, but names no clock: add -clock", io_delay_name(d), d.reference_object));
            return -1;
        }
        const int clock = network.clock(d.clock);
        if (clock < 0)
            return fail("STA-SRC-014", std::format("{} is relative to clock {}, which doesn't exist", io_delay_name(d), d.clock));
        return clock;
    }

    Result<double> io_reference(const ClockArrivals &clocks, const le::StaIoDelayData &d, int clock, int mm)
    {
        const ClockNetwork &network = clocks.network();
        const graph::TimingGraph &graph = network.graph();
        const int edge = d.clock_fall ? fall : rise;
        const Clock &c = network.clocks()[static_cast<std::size_t>(clock)];
        if (has_reference(d))
        {
            // Unset when the pin was deleted: the name is still there.
            const Index pin = d.reference_pin.id.valid() ? graph.netlist().pin(d.reference_pin) : netlist::none;
            double worst = unset;
            if (pin != netlist::none)
                each_vertex(graph, pin,
                            [&](VertexId v)
                            {
                                if (const int p = network.point(clock, v); p >= 0)
                                    for (int rf : {rise, fall})
                                        merge(worst, clocks.arrival(clock, p, mm, edge, rf), mm);
                            });
            if (!is_set(worst))
                return fail("STA-SRC-015", std::format("{} is relative to {}, which the {} edge of clock {} doesn't reach", io_delay_name(d), d.reference_object,
                                                       edge == rise ? "rising" : "falling", c.name));
            return worst;
        }
        double out = 0;
        if (!d.source_latency_included)
        {
            double worst = unset;
            for (std::size_t k = 0; k < c.source_latency.size(); ++k)
                merge(worst, clocks.source_latency(clock, k, mm, edge), mm);
            out += is_set(worst) ? worst : 0.0;
        }
        // Only an ideal clock's network latency stands for a register
        // outside; a propagated clock's network ends at the pins inside.
        if (!d.network_latency_included && !c.propagated)
            out += c.network_latency[mm][edge];
        return out;
    }

    template <typename Intern, typename Fn>
    void Arrivals::each_fanin(VertexId v, Intern intern, Fn fn, int only_mm, int only_rf) const
    {
        static constexpr int both[] = {0, 1};
        const auto some = [](int only) { return only < 0 ? std::span<const int>(both) : std::span<const int>(both).subspan(static_cast<std::size_t>(only), 1); };
        const std::span<const int> mms = some(only_mm), rfs = some(only_rf);
        const ClockNetwork &network = clocks_->network();
        const graph::TimingGraph &graph = network.graph();
        const delaycalc::DelayCalc &delays = *clocks_->delays_ptr();
        auto valid = [&](const ClockNetwork::At &at) { return network.clocks()[static_cast<std::size_t>(at.clock)].valid; };
        auto point = [&](const ClockNetwork::At &at) -> const ClockPoint & { return network.points(at.clock)[static_cast<std::size_t>(at.point)]; };
        const Exceptions &exceptions = *exceptions_;
        const bool plain = exceptions.empty(), passes = exceptions.passes(v);
        // With what its paths have matched at `v` in its tag, unless they are false.
        auto tagged = [&](Fanin f, Tag tag, const PathState &state)
        {
            if (exceptions.all_false(state, f.mm))
                return;
            tag.state = intern(state);
            if (tag.state == graph::none)
                return;
            f.tag = id(tag);
            fn(f);
        };
        // Data from an arrival before.
        auto data = [&](Fanin f)
        {
            if (!is_set(f.before) || !is_set(f.delay))
                return;
            f.from_tag = f.tag;
            if (!passes)
            {
                fn(f);
                return;
            }
            const Tag tag = Arrivals::tag(f.tag);
            PathState state = states_[tag.state];
            exceptions.advance(state, tag.clock, tag.edge, v, f.rf);
            tagged(f, tag, state);
        };
        // A start: at `v`, or at the pin before it. `bare`: `before` without the
        // clock's latency; NaN where that isn't told apart.
        auto give = [&](Fanin f, double bare = unset, double bare_external = 0)
        {
            if (!is_set(f.before) || !is_set(f.delay))
                return;
            if (plain)
            {
                fn(f);
                return;
            }
            const Tag tag = Arrivals::tag(f.tag);
            const VertexId at = f.from == graph::none ? v : f.from;
            VertexId source = graph::none;
            int source_rf = 0;
            // A clock that leaves its network as data also starts at its source.
            if (f.kind == Fanin::Kind::clock &&
                std::ranges::any_of(network.clocks()[static_cast<std::size_t>(tag.clock)].sources, [&](VertexId s) { return exceptions.starts_at(s); }))
                if (const auto way = clocks_->way(tag.clock, f.point, f.mm, tag.edge, f.from_rf); !way.empty())
                {
                    source = network.points(tag.clock)[static_cast<std::size_t>(way.front().point)].vertex;
                    source_rf = way.front().rf;
                }
            PathState state = exceptions.start(tag.clock, tag.edge, at, f.from_rf, source, source_rf);
            if (f.kind == Fanin::Kind::launch)
                exceptions.launch(state, v, f.rf);
            if (at != v)
                exceptions.advance(state, tag.clock, tag.edge, v, f.rf);
            tagged(f, tag, state);
            if (tag.clock >= 0 && is_set(bare) && exceptions.may_ignore_latency(state, tag.clock, tag.edge, f.mm))
            {
                Tag without = tag;
                without.no_latency = true;
                f.before = bare;
                f.reference = 0;
                f.external = bare_external;
                tagged(f, without, state);
            }
        };
        if (defines_clock(v))
        {
            // A clock that leads to no clock pin is data from its source on.
            const Index pin = graph.vertices()[v].pin;
            for (const ClockNetwork::At &at : network.at(v))
            {
                const ClockPoint &p = point(at);
                const Clock &clock = network.clocks()[static_cast<std::size_t>(at.clock)];
                if (!clock.valid || p.clock_path || !p.source)
                    continue;
                // An ideal clock's arrival leaves out the port's drive.
                const bool driven = !clock.generated && !p.propagated && graph.netlist().pins()[pin].is_port();
                for (int mm : mms)
                    for (int ce : {rise, fall})
                        for (int rf : rfs)
                            give({.kind = Fanin::Kind::source,
                                  .tag = id({at.clock, ce, true}),
                                  .mm = mm,
                                  .rf = rf,
                                  .from_rf = rf,
                                  .point = at.point,
                                  .before = clocks_->raw(at.clock, at.point, mm, ce, rf),
                                  .delay = driven ? delays.drive_delay(pin, clock.name, ce == fall, mm, rf) : 0.0});
            }
            return;
        }
        graph.for_each_in(
            v,
            [&](EdgeId e)
            {
                const VertexId from = graph.edges()[e].from;
                const ClockEdge kind = network.edge_kind(e);
                switch (kind)
                {
                case ClockEdge::none:
                    break;
                case ClockEdge::combinational:
                case ClockEdge::preset_clear:
                    for (const Arrival &a : at(from))
                        for (int mm : mms)
                            for (int i : {rise, fall})
                                for (int o : rfs)
                                    data({.kind = Fanin::Kind::data,
                                          .tag = a.tag,
                                          .mm = mm,
                                          .rf = o,
                                          .from_rf = i,
                                          .edge = e,
                                          .from = from,
                                          .before = a.v[mm][i],
                                          .delay = clocks_->data_delay(e, mm, i, o)});
                    // A clock leaving its network at this edge: from here on it is
                    // data, with computed delays even when the clock is ideal.
                    for (const ClockNetwork::At &c : network.at(from))
                    {
                        if (!valid(c) || !point(c).clock_path)
                            continue;
                        // (No clock goes through a preset or clear arc as one.)
                        const int next = network.point(c.clock, v);
                        if (kind == ClockEdge::combinational && (next < 0 || network.points(c.clock)[static_cast<std::size_t>(next)].clock_path))
                            continue;
                        const delaycalc::Transitions t = network.transitions(e);
                        for (int mm : mms)
                            for (int ce : {rise, fall})
                                for (int i : {rise, fall})
                                    for (int o : rfs)
                                        if (t.has[i][o])
                                            give({.kind = Fanin::Kind::clock,
                                                  .tag = id({c.clock, ce, true}),
                                                  .mm = mm,
                                                  .rf = o,
                                                  .from_rf = i,
                                                  .edge = e,
                                                  .from = from,
                                                  .point = c.point,
                                                  .before = clocks_->raw(c.clock, c.point, mm, ce, i),
                                                  .delay = clocks_->data_delay(e, mm, i, o)});
                    }
                    break;
                case ClockEdge::sequential:
                    // A register's or latch's clock to output.
                    for (const ClockNetwork::At &c : network.at(from))
                        if (valid(c))
                            for (int mm : mms)
                                for (int ce : {rise, fall})
                                    for (int i : {rise, fall})
                                        for (int o : rfs)
                                            give({.kind = Fanin::Kind::launch,
                                                  .tag = id({c.clock, ce, false}),
                                                  .mm = mm,
                                                  .rf = o,
                                                  .from_rf = i,
                                                  .edge = e,
                                                  .from = from,
                                                  .point = c.point,
                                                  .before = clocks_->arrival(c.clock, c.point, mm, ce, i),
                                                  .delay = clocks_->data_delay(e, mm, i, o)},
                                                 0.0);
                    break;
                }
            });
        if (const auto start = starts_.find(v); start != starts_.end())
            for (const Start &a : start->second)
                for (int mm : mms)
                    for (int rf : rfs)
                        give({.kind = Fanin::Kind::start,
                              .tag = a.tag,
                              .mm = mm,
                              .rf = rf,
                              .from_rf = rf,
                              .before = a.v[mm][rf],
                              .reference = a.reference[mm][rf],
                              .external = a.external[mm][rf]},
                             a.bare[mm][rf], a.bare_external[mm][rf]);
    }

    std::uint32_t Arrivals::find_state(const PathState &state) const
    {
        if (state.empty())
            return 0;
        const auto it = state_numbers_.find(state);
        return it == state_numbers_.end() ? graph::none : it->second;
    }

    void Arrivals::for_each_fanin(VertexId v, const std::function<void(const Fanin &)> &fn, int mm, int rf) const
    {
        each_fanin(v, [&](const PathState &state) { return find_state(state); }, fn, mm, rf);
    }

    TagId Arrivals::next(TagId id, VertexId v, int rf) const
    {
        if (!exceptions_->passes(v))
            return id;
        Tag to = tag(id);
        PathState state = states_[to.state];
        exceptions_->advance(state, to.clock, to.edge, v, rf);
        to.state = find_state(state);
        return to.state == graph::none ? no_tag : Arrivals::id(to);
    }

    namespace
    {
        // Numbers states while a level is computed in parallel: those known
        // before it by their number, new ones by the ones after, per chunk.
        // The chunks' new states are numbered in chunk order once it is
        // done, so numbers don't depend on the threads.
        struct NewStates
        {
            std::map<PathState, std::uint32_t> numbers;
            std::vector<const PathState *> list;
        };
    }

    class DataBuilder
    {
    public:
        DataBuilder(const le::Root &root, const ArrivalOptions &options, util::MessageLog *messages, Arrivals &out)
            : root_(root), options_(options), messages_(messages), out_(out), clocks_(*out.clocks_), network_(clocks_.network()), delays_(*clocks_.delays_ptr()),
              graph_(network_.graph()), n_(graph_.netlist()), sdc_(*network_.sdc_ptr())
        {
        }

        Result<void> run(util::Executor *executor)
        {
            if (auto read = read_input_delays(); !read)
                return read;
            out_.exceptions_ = Exceptions::build(root_, network_, [&](VertexId v) { return out_.starts_.contains(v); });
            if (options_.unconstrained || out_.exceptions_->has_delays())
                start_unconstrained();
            read_stops();
            read_ideal_latencies();

            const std::size_t vertices = graph_.vertices().size();
            out_.first_.assign(vertices, 0);
            out_.count_.assign(vertices, 0);
            constexpr std::size_t grain = 64;
            for (std::uint32_t level = 0; level < graph_.level_count(); ++level)
            {
                // Each chunk gathers into its own list; the lists are joined
                // in chunk order once the level is done.
                const auto vs = graph_.level_vertices(level);
                std::vector<std::vector<Arrival>> parts(util::Executor::chunk_count(vs.size(), grain));
                std::vector<NewStates> states(parts.size());
                auto body = [&](std::size_t begin, std::size_t end)
                {
                    std::vector<Arrival> here;
                    for (std::size_t i = begin; i < end; ++i)
                    {
                        here.clear();
                        vertex(vs[i], here, states[i / grain]);
                        out_.count_[vs[i]] = static_cast<std::uint32_t>(here.size());
                        std::vector<Arrival> &part = parts[i / grain];
                        part.insert(part.end(), here.begin(), here.end());
                    }
                };
                if (executor && vs.size() > grain)
                    executor->parallel_for(vs.size(), grain, body);
                else
                    body(0, vs.size());
                number_states(vs, grain, parts, states);
                std::size_t first = out_.arrivals_.size();
                for (VertexId v : vs)
                {
                    out_.first_[v] = first;
                    first += out_.count_[v];
                    out_.reached_ += out_.count_[v] != 0;
                }
                for (const std::vector<Arrival> &part : parts)
                    out_.arrivals_.insert(out_.arrivals_.end(), part.begin(), part.end());
            }
            report_unused_stops();
            return {};
        }

    private:
        const le::Root &root_;
        const ArrivalOptions &options_;
        util::MessageLog *messages_;
        Arrivals &out_;
        const ClockArrivals &clocks_;
        const ClockNetwork &network_;
        const delaycalc::DelayCalc &delays_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        const sdc::CompiledSdc &sdc_;

        // set_sense -type data -stop_propagation at a vertex.
        struct Stop
        {
            VertexId vertex;
            const std::vector<std::string> *clocks; // empty: every clock
            bool used = false;
        };
        std::vector<Stop> stops_;
        std::unordered_map<VertexId, std::vector<std::size_t>> stops_at_;

        void report(std::string_view id, util::Severity severity, const std::string &text) const
        {
            if (messages_)
                messages_->report(id, severity, text);
        }

        template <typename Get, typename Fn>
        void each(le::ChangeKlass klass, Get get, Fn fn) const
        {
            for (const sdc::CompiledConstraint *c : sdc_.of(klass))
                if (const auto *d = get(c->index, c->generation))
                    fn(*c, *d);
        }

        template <typename Fn>
        void each_vertex(Index pin, Fn fn) const
        {
            search::each_vertex(graph_, pin, fn);
        }

        // The worst of the starts with one tag, with its parts.
        void start(VertexId v, TagId tag, int mm, int rf, double reference, double external, double drive)
        {
            std::vector<Arrivals::Start> &starts = out_.starts_[v];
            auto it = std::ranges::find(starts, tag, &Arrivals::Start::tag);
            if (it == starts.end())
                it = starts.insert(it, {tag, {{unset, unset}, {unset, unset}}, {}, {}, {{unset, unset}, {unset, unset}}, {}});
            const double value = external + reference + drive, bare = external + drive;
            if (const double old = it->bare[mm][rf]; !is_set(old) || (mm == late ? bare > old : bare < old))
            {
                it->bare[mm][rf] = bare;
                it->bare_external[mm][rf] = external;
            }
            if (const double old = it->v[mm][rf]; is_set(old) && !(mm == late ? value > old : value < old))
                return;
            it->v[mm][rf] = value;
            it->reference[mm][rf] = reference;
            it->external[mm][rf] = external;
        }

        Result<void> read_input_delays()
        {
            std::vector<std::string> on_clocks;
            for (const sdc::CompiledConstraint *c : sdc_.of(le::ChangeKlass::StaIoDelay))
            {
                const le::StaIoDelayData *d = root_.get_sta_io_delay(le::StaIoDelayId{c->index, c->generation});
                if (!d || d->output)
                    continue;
                if (c->targets.unresolved)
                    report("STA-SRC-011", util::Severity::warning, std::format("{}: some of its objects are no longer in the design", io_delay_name(*d)));
                Tag tag;
                double relative[2] = {0, 0};
                const auto clock = io_clock(network_, *d);
                if (!clock)
                    return std::unexpected(clock.error());
                if (tag.clock = *clock; tag.clock >= 0)
                {
                    // A clock without edges was reported (STA-SRC-001...003, 008).
                    if (!valid(tag.clock))
                        continue;
                    tag.edge = d->clock_fall ? fall : rise;
                    for (int mm : {early, late})
                    {
                        auto r = io_reference(clocks_, *d, tag.clock, mm);
                        if (!r)
                            return std::unexpected(r.error());
                        relative[mm] = *r;
                    }
                }
                for (Index pin : c->targets.pins)
                {
                    const VertexId v = graph_.vertex(pin, true);
                    if (network_.is_clock_source(v))
                    {
                        on_clocks.push_back(n_.pin_name(pin));
                        continue;
                    }
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                            if (applies(d->min_max, mm) && applies(d->rf, rf))
                                start(v, Arrivals::id(tag), mm, rf, relative[mm], d->value, delays_.drive_delay(pin, d->clock, d->clock_fall, mm, rf));
                }
            }
            if (!on_clocks.empty())
            {
                std::ranges::sort(on_clocks);
                const auto rest = std::ranges::unique(on_clocks);
                on_clocks.erase(rest.begin(), rest.end());
                report("STA-SRC-013", util::Severity::info,
                       std::format("input delays on {} pin(s) where a clock is defined are ignored (first {}): the clock says when they switch", on_clocks.size(),
                                   on_clocks.front()));
            }
            return {};
        }

        // Inputs without an input delay, and with a set_max_delay or
        // set_min_delay in the mode the cases (-rise, -min, ...) one leaves out.
        void start_unconstrained()
        {
            const bool delays = out_.exceptions_->has_delays();
            for (VertexId v = 0; v < graph_.vertices().size(); ++v)
            {
                const graph::Vertex &vertex = graph_.vertices()[v];
                const netlist::FlatPin &pin = n_.pins()[vertex.pin];
                if (!vertex.drives || network_.is_clock_source(v) || !(pin.is_port() || n_.instances()[pin.instance].black_box()))
                    continue;
                bool given[2][2] = {{false, false}, {false, false}};
                if (const auto it = out_.starts_.find(v); it != out_.starts_.end())
                {
                    if (!delays)
                        continue;
                    for (const Arrivals::Start &s : it->second)
                        for (int mm : {early, late})
                            for (int rf : {rise, fall})
                                given[mm][rf] |= is_set(s.v[mm][rf]);
                }
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        if (!given[mm][rf])
                            start(v, 0, mm, rf, 0, 0, delays_.drive_delay(vertex.pin, {}, false, mm, rf));
            }
        }

        void read_stops()
        {
            each(le::ChangeKlass::StaClockSense, [&](auto i, auto g) { return root_.get_sta_clock_sense(le::StaClockSenseId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaClockSenseData &d)
                 {
                     if (d.data && d.sense == le::StaClockSenseKind::STOP_PROPAGATION)
                         for (Index pin : c.targets.pins)
                             each_vertex(pin,
                                         [&](VertexId v)
                                         {
                                             stops_at_[v].push_back(stops_.size());
                                             stops_.push_back({v, &d.clocks});
                                         });
                 });
        }

        void report_unused_stops() const
        {
            std::set<Index> used;
            for (const Stop &s : stops_)
                if (s.used)
                    used.insert(graph_.vertices()[s.vertex].pin);
            for (const Stop &s : stops_)
                if (const Index pin = graph_.vertices()[s.vertex].pin; used.insert(pin).second)
                    report("STA-SRC-016", util::Severity::warning,
                           std::format("set_sense -type data -stop_propagation on {} stops nothing: no clock it names gets there as data", n_.pin_name(pin)));
        }

        void read_ideal_latencies()
        {
            each(le::ChangeKlass::StaIdealLatency, [&](auto i, auto g) { return root_.get_sta_ideal_latency(le::StaIdealLatencyId{i, g}); },
                 [&](const sdc::CompiledConstraint &c, const le::StaIdealLatencyData &d)
                 {
                     for (Index pin : c.targets.pins)
                     {
                         const Index net = n_.pins()[pin].net;
                         if (net == netlist::none || !delays_.ideal(net))
                         {
                             report("STA-SRC-017", util::Severity::warning,
                                    std::format("set_ideal_latency on {} is ignored: it isn't on an ideal network (set_ideal_network)", n_.pin_name(pin)));
                             continue;
                         }
                         each_vertex(pin,
                                     [&](VertexId v)
                                     {
                                         Cases &latency = out_.ideal_latency_.try_emplace(v, Cases{}).first->second;
                                         for (int mm : {early, late})
                                             for (int rf : {rise, fall})
                                                 if (applies(d.min_max, mm) && applies(d.rf, rf))
                                                     latency[mm][rf] = d.value;
                                     });
                     }
                 });
        }

        bool valid(int clock) const { return network_.clocks()[static_cast<std::size_t>(clock)].valid; }

        void vertex(VertexId v, std::vector<Arrival> &out, NewStates &states)
        {
            Gather gather(out);
            out_.each_fanin(
                v,
                [&](const PathState &state)
                {
                    if (const std::uint32_t known = out_.find_state(state); known != graph::none)
                        return known;
                    const auto [it, added] = states.numbers.try_emplace(state, static_cast<std::uint32_t>(out_.states_.size() + states.list.size()));
                    if (added)
                        states.list.push_back(&it->first);
                    return it->second;
                },
                [&](const Fanin &f) { gather(f.tag, f.mm, f.rf, f.before + f.delay); });
            finish(v, out);
        }

        // Gives a level's new states their numbers, in its arrivals too.
        void number_states(std::span<const VertexId> vs, std::size_t grain, std::vector<std::vector<Arrival>> &parts, const std::vector<NewStates> &states)
        {
            const std::size_t known = out_.states_.size();
            for (std::size_t p = 0; p < parts.size(); ++p)
            {
                if (states[p].list.empty())
                    continue;
                std::vector<std::uint32_t> numbers;
                for (const PathState *state : states[p].list)
                {
                    const auto [it, added] = out_.state_numbers_.try_emplace(*state, static_cast<std::uint32_t>(out_.states_.size()));
                    if (added)
                        out_.states_.push_back(*state);
                    numbers.push_back(it->second);
                }
                auto at = parts[p].begin();
                for (std::size_t i = p * grain; i < std::min(vs.size(), (p + 1) * grain); ++i)
                {
                    const auto end = at + out_.count_[vs[i]];
                    for (auto a = at; a != end; ++a)
                        if (Tag tag = Arrivals::tag(a->tag); tag.state >= known)
                        {
                            tag.state = numbers[tag.state - known];
                            a->tag = Arrivals::id(tag);
                        }
                    std::ranges::sort(at, end, {}, &Arrival::tag);
                    at = end;
                }
            }
        }

        void finish(VertexId v, std::vector<Arrival> &out)
        {
            const ModeArcs &arcs = *network_.arcs_ptr();
            for (int rf : {rise, fall})
                if (!arcs.makes(v, rf))
                    for (Arrival &a : out)
                        a.v[early][rf] = a.v[late][rf] = unset;
            if (const auto it = stops_at_.find(v); it != stops_at_.end())
                for (std::size_t s : it->second)
                    std::erase_if(out,
                                  [&](const Arrival &a)
                                  {
                                      const Tag tag = Arrivals::tag(a.tag);
                                      const std::vector<std::string> &names = *stops_[s].clocks;
                                      if (!tag.clock_as_data ||
                                          (!names.empty() && std::ranges::find(names, network_.clocks()[static_cast<std::size_t>(tag.clock)].name) == names.end()))
                                          return false;
                                      stops_[s].used = true;
                                      return true;
                                  });
            if (const Cases *latency = out_.ideal_latency(v))
                for (Arrival &a : out)
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                            a.v[mm][rf] += (*latency)[mm][rf];
            std::erase_if(out, [](const Arrival &a) { return !is_set(a.v[0][0]) && !is_set(a.v[0][1]) && !is_set(a.v[1][0]) && !is_set(a.v[1][1]); });
            std::ranges::sort(out, {}, &Arrival::tag);
        }
    };

    Result<std::shared_ptr<const Arrivals>> Arrivals::run(const le::Root &root, std::shared_ptr<const ClockArrivals> clocks, const ArrivalOptions &options,
                                                          util::Executor *executor, util::MessageLog *messages)
    {
        auto out = std::make_shared<Arrivals>();
        out->clocks_ = std::move(clocks);
        if (auto done = DataBuilder(root, options, messages, *out).run(executor); !done)
            return std::unexpected(done.error());
        return out;
    }

    // The low half is the clock's, 0 for none; then no_latency, then the state.
    Tag Arrivals::tag(TagId id)
    {
        Tag out;
        if (const auto clock = static_cast<std::uint32_t>(id); clock != 0)
            out = {static_cast<int>((clock - 1) / 4), static_cast<int>((clock - 1) & 1), ((clock - 1) & 2) != 0};
        out.no_latency = (id >> 32) & 1;
        out.state = static_cast<std::uint32_t>(id >> 33);
        return out;
    }

    TagId Arrivals::id(const Tag &tag)
    {
        const TagId clock = tag.clock < 0 ? 0 : 1 + 4 * static_cast<TagId>(tag.clock) + (tag.clock_as_data ? 2 : 0) + static_cast<TagId>(tag.edge);
        return clock | TagId{tag.no_latency} << 32 | TagId{tag.state} << 33;
    }

    bool Arrivals::defines_clock(graph::VertexId v) const
    {
        const ClockNetwork &network = clocks_->network();
        return network.is_clock_source(v) &&
               std::ranges::any_of(network.at(v),
                                   [&](const ClockNetwork::At &at)
                                   {
                                       return network.clocks()[static_cast<std::size_t>(at.clock)].valid &&
                                              network.points(at.clock)[static_cast<std::size_t>(at.point)].source;
                                   });
    }

    const Arrival *Arrivals::find(graph::VertexId v, TagId tag) const
    {
        const auto here = at(v);
        const auto it = std::ranges::lower_bound(here, tag, {}, &Arrival::tag);
        return it != here.end() && it->tag == tag ? &*it : nullptr;
    }
}
