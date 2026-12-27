#include "search/arrivals.hpp"

#include "util/held_messages.hpp"
#include "util/reuse.hpp"
#include "util/same_bits.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <set>
#include <span>
#include <type_traits>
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

        // An arrival with its spreads. A full run without
        // statistical timing gathers plain ones.
        struct Worked : Arrival
        {
            Spread spread[2][2];
        };
        template <typename Kind>
        constexpr bool has_spread = std::is_same_v<Kind, Worked>;

        // A vertex's arrivals while they are gathered: a tag is added with
        // its first value.
        template <typename Kind>
        class Gather
        {
        public:
            explicit Gather(std::vector<Kind> &out) : out_(out) {}

            void operator()(TagId tag, int mm, int rf, double value, const Spread &spread)
            {
                if (!is_set(value))
                    return;
                auto it = std::ranges::find(out_, tag, &Arrival::tag);
                if (it == out_.end())
                {
                    Kind a{};
                    static_cast<Arrival &>(a) = {tag, {{unset, unset}, {unset, unset}}};
                    it = out_.insert(it, a);
                }
                // (What hasn't come yet, at a latch, says nothing.)
                if constexpr (has_spread<Kind>)
                    if (!std::isinf(value))
                    {
                        const double old = it->v[mm][rf];
                        it->spread[mm][rf] = is_set(old) && !std::isinf(old) ? worst(it->spread[mm][rf], spread) : spread;
                    }
                merge(it->v[mm][rf], value, mm);
            }

        private:
            std::vector<Kind> &out_;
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

    Result<IoReference> io_reference(const ClockArrivals &clocks, const le::StaIoDelayData &d, int clock, int mm)
    {
        const ClockNetwork &network = clocks.network();
        const graph::TimingGraph &graph = network.graph();
        const int edge = d.clock_fall ? fall : rise;
        const Clock &c = network.clocks()[static_cast<std::size_t>(clock)];
        if (has_reference(d))
        {
            // Unset when the pin was deleted: the name is still there.
            const Index pin = d.reference_pin.id.valid() ? graph.netlist().pin(d.reference_pin) : netlist::none;
            IoReference out{unset, {}};
            if (pin != netlist::none)
                each_vertex(graph, pin,
                            [&](VertexId v)
                            {
                                if (const int p = network.point(clock, v); p >= 0)
                                    for (int rf : {rise, fall})
                                    {
                                        const double at = clocks.arrival(clock, p, mm, edge, rf);
                                        if (is_set(at))
                                        {
                                            const Spread here = clocks.spread(clock, p, mm, edge, rf);
                                            out.spread = is_set(out.time) ? worst(out.spread, here) : here;
                                        }
                                        merge(out.time, at, mm);
                                    }
                            });
            if (!is_set(out.time))
                return fail("STA-SRC-015", std::format("{} is relative to {}, which the {} edge of clock {} doesn't reach", io_delay_name(d), d.reference_object,
                                                       edge == rise ? "rising" : "falling", c.name));
            return out;
        }
        IoReference out;
        if (!d.source_latency_included)
        {
            double worst = unset;
            for (std::size_t k = 0; k < c.source_latency.size(); ++k)
            {
                merge(worst, clocks.source_latency(clock, k, mm, edge), mm);
                const Spread here = clocks.source_spread(clock, k, mm, edge);
                out.spread = k == 0 ? here : search::worst(out.spread, here);
            }
            out.time += is_set(worst) ? worst : 0.0;
        }
        // Only an ideal clock's network latency stands for a register
        // outside; a propagated clock's network ends at the pins inside.
        if (!d.network_latency_included && !c.propagated)
            out.time += c.network_latency[mm][edge];
        return out;
    }

    template <typename Give>
    void Arrivals::each_borrow(VertexId v, std::span<const int> rfs, Give give) const
    {
        const auto arcs = latch_outputs_.find(v);
        if (arcs == latch_outputs_.end())
            return;
        const ClockNetwork &network = clocks_->network();
        constexpr double never = -std::numeric_limits<double>::infinity();
        // Data goes on as late as it comes at the deviations asked for, and exactly
        // then: what comes round a loop of latches doesn't add up without end.
        const double sigmas = clocks_->sigmas();
        for (const LatchArc &arc : arcs->second)
        {
            const VertexId data = graph().edges()[arc.edge].from;
            const int opening = arc.enable.opening;
            for (const ClockNetwork::At &c : network.at(arc.enable.pin))
            {
                const Clock &clock = network.clocks()[static_cast<std::size_t>(c.clock)];
                const ClockPoint &point = network.points(c.clock)[static_cast<std::size_t>(c.point)];
                if (!clock.valid)
                    continue;
                for (int closes : {rise, fall})
                {
                    const int opens = opening_edge(point, closes, opening);
                    if (opens < 0 || !point.reaches(closes, 1 - opening))
                        continue;
                    // After the edge that opens the latch.
                    const double opened = clocks_->arrival(c.clock, c.point, early, opens, opening);
                    const double closed = clocks_->arrival(c.clock, c.point, late, closes, 1 - opening) +
                                          margin(sigmas, clocks_->spread(c.clock, c.point, late, closes, 1 - opening));
                    for (int i : {rise, fall})
                    {
                        double worst = never;
                        TagId from = 0;
                        if (borrowing_ != Borrowing::tags)
                            for (const Arrival &a : at(data))
                            {
                                const Tag tag = Arrivals::tag(a.tag);
                                // (The paths of a tag without latency have one with it too.)
                                if (tag.clock < 0 || tag.no_latency || !is_set(a.v[late][i]))
                                    continue;
                                const LatchPair &pair = latch_pair(tag, c.clock, opens, closes);
                                if (!pair.timed)
                                    continue;
                                double opening_after = pair.relation.opening;
                                if (!exceptions_->empty())
                                {
                                    const Effect effect =
                                        exceptions_->effect(states_[tag.state], pair.exceptions, tag.clock, tag.edge, c.clock, closes, data, i, late);
                                    if (!effect.timed)
                                        continue;
                                    // A multicycle gives the data another opening.
                                    opening_after += moved({}, effect.multicycle, network.clocks()[static_cast<std::size_t>(tag.clock)].period, clock.period).setup;
                                }
                                double comes = a.v[late][i] + margin(sigmas, spread(a, late, i)) - opening_after;
                                if (!(comes > opened))
                                    continue;
                                // The latch keeps nothing that comes after it closes.
                                const double latest = std::max(opened, pair.relation.open_for + closed);
                                comes = latch_unsettled_.contains(v) ? latest : std::min(comes, latest);
                                if (comes > worst)
                                {
                                    worst = comes;
                                    from = a.tag;
                                }
                            }
                        if (worst == never && borrowing_ == Borrowing::done)
                            continue;
                        for (int o : rfs)
                            give({.kind = Fanin::Kind::borrow,
                                  .tag = id({c.clock, opens, false}),
                                  .from_tag = from,
                                  .mm = late,
                                  .rf = o,
                                  .from_rf = opening,
                                  .edge = arc.edge,
                                  .from = arc.enable.pin,
                                  .point = c.point,
                                  .before = worst,
                                  .delay = clocks_->data_delay(arc.edge, late, i, o),
                                  .spread = clocks_->data_spread(arc.edge, late, i, o),
                                  .data_rf = i,
                                  .reference = opened,
                                  .external = worst - opened},
                                 worst - opened, worst - opened);
                    }
                }
            }
        }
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
        auto give = [&](Fanin f, double bare = unset, double bare_external = 0, const Spread &bare_spread = {})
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
            if (f.kind == Fanin::Kind::launch || f.kind == Fanin::Kind::borrow)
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
                f.before_spread = bare_spread;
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
                        {
                            const Spread drive = driven && clocks_->sigmas() != 0 ? clocks_->derates().spread_of(delays.drive_variation(pin, clock.name, ce == fall, mm, rf), mm) : Spread{};
                            give({.kind = Fanin::Kind::source,
                                  .tag = id({at.clock, ce, true}),
                                  .mm = mm,
                                  .rf = rf,
                                  .from_rf = rf,
                                  .point = at.point,
                                  .before = clocks_->raw(at.clock, at.point, mm, ce, rf),
                                  .delay = driven ? delays.drive_delay(pin, clock.name, ce == fall, mm, rf) : 0.0,
                                  .before_spread = clocks_->spread(at.clock, at.point, mm, ce, rf),
                                  .spread = drive});
                        }
            }
            return;
        }
        graph.for_each_in(
            v,
            [&, varied = clocks_->sigmas() != 0](EdgeId e)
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
                                          .delay = clocks_->data_delay(e, mm, i, o),
                                          .before_spread = varied ? spread(a, mm, i) : Spread{},
                                          .spread = varied ? clocks_->data_spread(e, mm, i, o) : Spread{}});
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
                                                  .delay = clocks_->data_delay(e, mm, i, o),
                                                  .before_spread = clocks_->spread(c.clock, c.point, mm, ce, i),
                                                  .spread = clocks_->data_spread(e, mm, i, o)});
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
                                                  .delay = clocks_->data_delay(e, mm, i, o),
                                                  .before_spread = clocks_->spread(c.clock, c.point, mm, ce, i),
                                                  .spread = clocks_->data_spread(e, mm, i, o)},
                                                 0.0);
                    break;
                }
            });
        if (only_mm != early)
            each_borrow(v, rfs, give);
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
                              .before_spread = a.spread[mm][rf],
                              .reference = a.reference[mm][rf],
                              .external = a.external[mm][rf]},
                             a.bare[mm][rf], a.bare_external[mm][rf], a.bare_spread[mm][rf]);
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
        DataBuilder(const le::Root &root, const ArrivalOptions &options, util::HeldMessages *messages, Arrivals &out)
            : root_(root), options_(options), messages_(messages), out_(out), clocks_(*out.clocks_), network_(clocks_.network()), delays_(*clocks_.delays_ptr()),
              graph_(network_.graph()), n_(graph_.netlist()), sdc_(*network_.sdc_ptr()), varied_(clocks_.sigmas() != 0), skewed_(clocks_.skewed())
        {
        }

        Result<void> run(util::Executor *executor)
        {
            if (auto read = read_input_delays(); !read)
                return read;
            out_.exceptions_ = Exceptions::build(root_, network_, [&](VertexId v) { return out_.starts_.contains(v); }, options_.every_exception);
            if (options_.unconstrained || out_.exceptions_->has_delays())
                start_unconstrained();
            read_stops();
            for (std::size_t i = 0; i < out_.stops_.size(); ++i)
                stops_at_[out_.stops_[i].vertex].push_back(i);
            read_ideal_latencies();
            find_latches();

            const std::size_t vertices = graph_.vertices().size();
            graph::fill(out_.first_, vertices);
            graph::fill(out_.count_, vertices);
            if (varied_)
                propagate<Worked>(executor);
            else
                propagate<Arrival>(executor);
            order_states();
            borrow(executor);
            report_unused_stops();
            return {};
        }

        template <typename Kind>
        void propagate(util::Executor *executor)
        {
            constexpr std::size_t grain = 64;
            for (std::uint32_t level = 0; level < graph_.level_count(); ++level)
            {
                // Each chunk gathers into its own list; the lists are joined
                // in chunk order once the level is done.
                const auto vs = graph_.level_vertices(level);
                std::vector<std::vector<Kind>> parts(util::Executor::chunk_count(vs.size(), grain));
                std::vector<NewStates> states(parts.size());
                auto body = [&](std::size_t begin, std::size_t end)
                {
                    std::vector<Kind> here;
                    for (std::size_t i = begin; i < end; ++i)
                    {
                        here.clear();
                        vertex(vs[i], here, states[i / grain]);
                        out_.count_[vs[i]] = static_cast<std::uint32_t>(here.size());
                        std::vector<Kind> &part = parts[i / grain];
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
                for (const std::vector<Kind> &part : parts)
                    if constexpr (has_spread<Kind>)
                        append(part);
                    else
                        out_.arrivals_.insert(out_.arrivals_.end(), part.begin(), part.end());
            }
        }

        // Brings out_, the last result, up to date with clocks_, which it already
        // has. False when it has to be made anew: out_ is then good for nothing.
        Result<bool> update(const ClockNetwork &before, const delaycalc::DelayChanges &delays, const ClockChanges &clocks, std::size_t full_above,
                            util::Executor *executor, ArrivalChanges &changes)
        {
            const auto starts = std::exchange(out_.starts_, {});
            const auto ideal = std::exchange(out_.ideal_latency_, {});
            if (auto read = read_input_delays(); !read)
                return std::unexpected(read.error());
            const graph::GraphChanges &other = delays.graph;
            const auto vertices = static_cast<VertexId>(graph_.vertices().size());
            if (other.any() && !refit(before.graph(), other))
                return false;
            const bool same_sdc = !other.any() && before.sdc_ptr() == network_.sdc_ptr();
            // (Starts at other pins show below.)
            if (!same_sdc)
            {
                auto exceptions = Exceptions::build(root_, network_, [&](VertexId v) { return out_.starts_.contains(v); }, options_.every_exception);
                if (!exceptions->same_as(*out_.exceptions_, other))
                    return false;
                out_.exceptions_ = std::move(exceptions);
            }
            // The edges paired at the latches are of the clocks not kept apart.
            if (!same_sdc && !(ClocksApart(root_, network_) == out_.apart_))
                return false;
            if (options_.unconstrained || out_.exceptions_->has_delays())
                start_unconstrained();
            if (!same_sdc)
            {
                const auto stops = std::exchange(out_.stops_, {});
                read_stops();
                if (!std::ranges::equal(stops, out_.stops_, [](const auto &a, const auto &b) { return a.vertex == b.vertex && a.clocks == b.clocks; }))
                    return false;
                out_.stops_ = stops;
            }
            for (std::size_t i = 0; i < out_.stops_.size(); ++i)
                stops_at_[out_.stops_[i].vertex].push_back(i);
            read_ideal_latencies();

            pending_.assign(graph_.level_count(), {});
            queued_.assign(graph_.vertices().size(), 0);
            const auto queue = [&](VertexId v)
            {
                if (std::exchange(queued_[v], std::uint8_t(1)) == 0)
                    pending_[graph_.level(v)].push_back(v);
            };
            for (VertexId v = other.vertices; v < vertices; ++v)
                queue(v);
            for (EdgeId e : other.other_edges)
                queue(graph_.edges()[e].to);
            if (starts.size() != out_.starts_.size())
                return false;
            for (const auto &[v, now] : out_.starts_)
            {
                const auto it = starts.find(v);
                if (it == starts.end() || !std::ranges::equal(it->second, now, {}, &Arrivals::Start::tag, &Arrivals::Start::tag))
                    return false;
                if (!std::ranges::equal(it->second, now,
                                        [](const Arrivals::Start &a, const Arrivals::Start &b)
                                        {
                                            return util::same_bits(a.v, b.v) && util::same_bits(a.reference, b.reference) && util::same_bits(a.external, b.external) &&
                                                   util::same_bits(a.bare, b.bare) && util::same_bits(a.bare_external, b.bare_external) &&
                                                   util::same_bits(a.spread, b.spread) && util::same_bits(a.bare_spread, b.bare_spread);
                                        }))
                    queue(v);
            }
            const auto other_latency = [&](const auto &here, const auto &there)
            {
                for (const auto &[v, latency] : here)
                    if (const auto it = there.find(v); v < other.vertices && (it == there.end() || it->second != latency))
                        changes.ideal.push_back(v);
            };
            other_latency(ideal, out_.ideal_latency_);
            other_latency(out_.ideal_latency_, ideal);
            for (VertexId v : changes.ideal)
                queue(v);

            if (!clocks.vertices.empty() || clocks.ways)
                // Paths from a clock used as data are also tagged by where its way there starts.
                for (const Clock &clock : network_.clocks())
                    if (std::ranges::any_of(clock.sources, [&](VertexId v) { return out_.exceptions_->starts_at(v); }))
                        return false;
            for (VertexId v : clocks.vertices)
            {
                queue(v);
                graph_.for_each_out(v, [&](EdgeId e) { queue(graph_.edges()[e].to); });
            }
            for (EdgeId e : delays.edges)
                queue(graph_.edges()[e].to);
            for (Index port : delays.ports)
                queue(graph_.vertex(port, true));

            constexpr std::size_t grain = 64;
            for (std::uint32_t level = 0; level < graph_.level_count(); ++level)
            {
                const std::vector<VertexId> vs = std::move(pending_[level]);
                if (vs.empty())
                    continue;
                if ((changes.worked_out += vs.size()) > full_above)
                    return false;
                if (!out_.through_latch_.empty() && std::ranges::any_of(vs, [&](VertexId v) { return out_.through_latch_[v] != 0; }))
                    return false;
                struct Part
                {
                    std::vector<VertexId> changed;
                    // Those with other tags, how many each has, and those in a row.
                    std::vector<std::pair<VertexId, std::uint32_t>> other_tags;
                    std::vector<Worked> arrivals;
                    bool other_states = false;
                };
                std::vector<Part> parts(util::Executor::chunk_count(vs.size(), grain));
                auto body = [&](std::size_t begin, std::size_t end)
                {
                    Part &part = parts[begin / grain];
                    std::vector<Worked> here;
                    for (std::size_t i = begin; i < end; ++i)
                    {
                        here.clear();
                        NewStates states;
                        vertex(vs[i], here, states);
                        const auto old = std::span(out_.arrivals_).subspan(out_.first_[vs[i]], out_.count_[vs[i]]);
                        if (!states.list.empty())
                        {
                            part.other_states = true;
                            return;
                        }
                        if (!std::ranges::equal(old, here, {}, &Arrival::tag, &Worked::tag))
                        {
                            part.other_tags.emplace_back(vs[i], static_cast<std::uint32_t>(here.size()));
                            part.arrivals.insert(part.arrivals.end(), here.begin(), here.end());
                            part.changed.push_back(vs[i]);
                            continue;
                        }
                        if (std::ranges::equal(old, here, [&](const Arrival &a, const Worked &b)
                                               { return util::same_bits(a.v, b.v) && (!varied_ || same_spreads(a, b)); }))
                            continue;
                        put(here, out_.first_[vs[i]]);
                        part.changed.push_back(vs[i]);
                    }
                };
                if (executor && vs.size() > grain)
                    executor->parallel_for(vs.size(), grain, body);
                else
                    for (std::size_t begin = 0; begin < vs.size(); begin += grain)
                        body(begin, std::min(vs.size(), begin + grain));
                for (const Part &part : parts)
                {
                    if (part.other_states)
                        return false;
                    std::span<const Worked> next = part.arrivals;
                    for (const auto &[v, count] : part.other_tags)
                    {
                        // The clock edges that meet at a latch may be others.
                        if (out_.latch_data_.contains(v))
                            return false;
                        replace(v, next.first(count));
                        next = next.subspan(count);
                        changes.other_tags.push_back(v);
                    }
                    for (VertexId v : part.changed)
                    {
                        changes.vertices.push_back(v);
                        each_next(v, queue);
                    }
                }
            }
            if (out_.unused_ > out_.arrivals_.size() / 2)
                return false;
            report_unsettled();
            report_unused_stops();
            return true;
        }

    private:
        // Makes room in out_ for what is new in the graph, without arrivals, and
        // forgets what isn't in it any more. False when latches are new or gone, or
        // something may pass data on through one, or may not any more.
        bool refit(const graph::TimingGraph &before, const graph::GraphChanges &other)
        {
            const auto through = [&](VertexId v) { return !out_.through_latch_.empty() && v < other.vertices && out_.through_latch_[v] != 0; };
            if (std::ranges::any_of(other.drivers, through))
                return false;
            for (const graph::TimingGraph *g : {&before, &graph_})
                for (EdgeId e = other.edges; e < g->edges().size(); ++e)
                    if (g->edges()[e].latch_d_q)
                        return false;
            for (std::size_t v = other.vertices; v < out_.count_.size(); ++v)
            {
                out_.unused_ += out_.count_[v];
                out_.reached_ -= out_.count_[v] != 0;
            }
            const std::size_t vertices = graph_.vertices().size();
            graph::refit(out_.first_, other.vertices, vertices);
            graph::refit(out_.count_, other.vertices, vertices);
            if (!out_.through_latch_.empty())
                graph::refit(out_.through_latch_, other.vertices, vertices);
            return true;
        }

        bool same_spreads(const Arrival &a, const Worked &b) const
        {
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    if (!same_bits(out_.spread(a, mm, rf), b.spread[mm][rf]))
                        return false;
            return true;
        }
        void put(std::span<const Worked> now, std::size_t at)
        {
            for (std::size_t i = 0; i < now.size(); ++i)
            {
                out_.arrivals_[at + i] = now[i];
                if (varied_)
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                        {
                            const Spread &s = now[i].spread[mm][rf];
                            out_.variances_[at + i].v[mm][rf] = s.variance;
                            if (skewed_)
                                out_.thirds_[at + i].v[mm][rf] = s.third;
                        }
            }
        }
        void append(std::span<const Worked> now)
        {
            const std::size_t at = out_.arrivals_.size();
            out_.arrivals_.insert(out_.arrivals_.end(), now.begin(), now.end());
            if (varied_)
            {
                out_.variances_.resize(at + now.size());
                if (skewed_)
                    out_.thirds_.resize(at + now.size());
                put(now, at);
            }
        }
        // Changes a vertex's list with fn, which may leave it shorter.
        template <typename Fn>
        void rearrange(VertexId v, Fn fn)
        {
            std::vector<Worked> here;
            for (const Arrival &a : out_.at(v))
            {
                here.push_back({a, {}});
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        here.back().spread[mm][rf] = out_.spread(a, mm, rf);
            }
            fn(here);
            put(here, out_.first_[v]);
            out_.count_[v] = static_cast<std::uint32_t>(here.size());
        }

        // Gives a vertex other arrivals, at the end when they don't fit where the old ones were.
        void replace(VertexId v, std::span<const Worked> now)
        {
            out_.reached_ += now.empty() ? 0 : 1;
            out_.reached_ -= out_.count_[v] == 0 ? 0 : 1;
            if (now.size() > out_.count_[v])
            {
                out_.unused_ += out_.count_[v];
                out_.first_[v] = out_.arrivals_.size();
                append(now);
            }
            else
            {
                out_.unused_ += out_.count_[v] - now.size();
                put(now, out_.first_[v]);
            }
            out_.count_[v] = static_cast<std::uint32_t>(now.size());
        }

        // Numbers the states in their own order, not in that they were met.
        void order_states()
        {
            std::vector<std::uint32_t> numbers(out_.states_.size());
            std::uint32_t next = 0;
            for (auto &[state, number] : out_.state_numbers_)
            {
                numbers[number] = next;
                out_.states_[next] = state;
                number = next++;
            }
            if (std::ranges::is_sorted(numbers))
                return;
            for (Arrival &a : out_.arrivals_)
                if (Tag tag = Arrivals::tag(a.tag); tag.state != 0)
                {
                    tag.state = numbers[tag.state];
                    a.tag = Arrivals::id(tag);
                }
            for (VertexId v = 0; v < out_.count_.size(); ++v)
                if (!std::ranges::is_sorted(out_.at(v), {}, &Arrival::tag))
                    rearrange(v, [](std::vector<Worked> &here) { std::ranges::sort(here, {}, &Worked::tag); });
        }

        // Vertices to work out again, by level.
        std::vector<std::vector<VertexId>> pending_;
        std::vector<std::uint8_t> queued_;
        const le::Root &root_;
        const ArrivalOptions &options_;
        util::HeldMessages *messages_;
        Arrivals &out_;
        const ClockArrivals &clocks_;
        const ClockNetwork &network_;
        const delaycalc::DelayCalc &delays_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        const sdc::CompiledSdc &sdc_;
        bool varied_; // whether timing is statistical
        bool skewed_; // ClockArrivals::skewed()

        using Stop = Arrivals::Stop;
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
        void start(VertexId v, TagId tag, int mm, int rf, const IoReference &from, double external, double drive, const Spread &drive_spread)
        {
            std::vector<Arrivals::Start> &starts = out_.starts_[v];
            auto it = std::ranges::find(starts, tag, &Arrivals::Start::tag);
            if (it == starts.end())
                it = starts.insert(it, {tag, {{unset, unset}, {unset, unset}}, {}, {}, {{unset, unset}, {unset, unset}}, {}});
            const double reference = from.time;
            const bool first = !is_set(it->v[mm][rf]);
            it->spread[mm][rf] = first ? from.spread + drive_spread : worst(it->spread[mm][rf], from.spread + drive_spread);
            it->bare_spread[mm][rf] = first ? drive_spread : worst(it->bare_spread[mm][rf], drive_spread);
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
                IoReference relative[2];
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
                                start(v, Arrivals::id(tag), mm, rf, relative[mm], d->value, delays_.drive_delay(pin, d->clock, d->clock_fall, mm, rf),
                                      varied_ ? clocks_.derates().spread_of(delays_.drive_variation(pin, d->clock, d->clock_fall, mm, rf), mm) : Spread{});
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
                            start(v, 0, mm, rf, {}, 0, delays_.drive_delay(vertex.pin, {}, false, mm, rf),
                                  varied_ ? clocks_.derates().spread_of(delays_.drive_variation(vertex.pin, {}, false, mm, rf), mm) : Spread{});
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
                                             out_.stops_.push_back({v, d.clocks});
                                         });
                 });
        }

        void report_unused_stops() const
        {
            std::set<Index> used;
            for (const Stop &s : out_.stops_)
                if (s.used)
                    used.insert(graph_.vertices()[s.vertex].pin);
            for (const Stop &s : out_.stops_)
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

        template <typename Kind>
        void vertex(VertexId v, std::vector<Kind> &out, NewStates &states)
        {
            Gather<Kind> gather(out);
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
                [&](const Fanin &f) { gather(f.tag, f.mm, f.rf, f.before + f.delay, f.before_spread + f.spread); });
            finish(v, out);
        }

        // Latches whose data may go on through them.
        void find_latches()
        {
            for (EdgeId e = 0; e < graph_.edges().size(); ++e)
            {
                const graph::Edge &edge = graph_.edges()[e];
                if (edge.removed || !edge.latch_d_q)
                    continue;
                if (const auto [it, added] = out_.latch_data_.try_emplace(edge.from); added)
                    it->second = latch_enables_of(graph_, edge.from);
                if (!network_.arcs_ptr()->disabled(e))
                    for (const LatchEnable &enable : latch_enables(graph_, e))
                        out_.latch_outputs_[edge.to].push_back({e, enable});
            }
        }

        // The edges of what arrives at the latches against their clocks'.
        void pair_latches()
        {
            out_.apart_ = ClocksApart(root_, network_);
            for (const auto &[data, enables] : out_.latch_data_)
                for (const Arrival &a : out_.at(data))
                {
                    const Tag tag = Arrivals::tag(a.tag);
                    if (tag.clock < 0)
                        continue;
                    for (const LatchEnable &enable : enables)
                        for (const ClockNetwork::At &c : network_.at(enable.pin))
                            for (int closes : {rise, fall})
                            {
                                const ClockPoint &point = network_.points(c.clock)[static_cast<std::size_t>(c.point)];
                                const int opens = opening_edge(point, closes, enable.opening);
                                if (!valid(c.clock) || opens < 0 || !point.reaches(closes, 1 - enable.opening))
                                    continue;
                                const auto [it, added] = out_.latch_pairs_.try_emplace(Arrivals::pair_key(tag, c.clock, opens, closes));
                                if (!added)
                                    continue;
                                LatchPair &pair = it->second;
                                pair.timed = !out_.apart_(tag.clock, c.clock);
                                if (!pair.timed)
                                    continue;
                                const Clock &from = network_.clocks()[static_cast<std::size_t>(tag.clock)], &to = network_.clocks()[static_cast<std::size_t>(c.clock)];
                                pair.relation = relate_latch({from.waveform, tag.edge, from.period}, {to.waveform, opens, to.period}, {to.waveform, closes, to.period},
                                                             options_.edge_limit);
                                pair.exceptions = out_.exceptions_->between(tag.clock, tag.edge, c.clock, closes);
                            }
                }
        }

        // An order to follow data in that goes through latches too: a vertex has a
        // higher level than those before it, but where a loop of latches comes
        // round again.
        struct Order
        {
            std::vector<std::uint32_t> level;
            // Vertices with one number are on loops together.
            std::vector<std::uint32_t> loop;
            std::uint32_t levels = 0;
        };

        template <typename Fn>
        void each_next(VertexId v, Fn fn) const
        {
            graph_.for_each_out(v,
                                [&](EdgeId e)
                                {
                                    const ClockEdge kind = network_.edge_kind(e);
                                    if (kind == ClockEdge::combinational || kind == ClockEdge::preset_clear ||
                                        (graph_.edges()[e].latch_d_q && !network_.arcs_ptr()->disabled(e)))
                                        fn(graph_.edges()[e].to);
                                });
        }

        // From the latches' outputs on: a depth-first walk (Tarjan's, which finds the
        // loops) backwards; edges against that order are the loops' last ones.
        Order order(std::span<const VertexId> outputs) const
        {
            const std::size_t n = graph_.vertices().size();
            constexpr std::uint32_t unseen = graph::none;
            Order out{std::vector<std::uint32_t>(n, 0), std::vector<std::uint32_t>(n, unseen)};
            std::vector<std::uint32_t> index(n, unseen), low(n, 0), place(n, 0);
            std::vector<VertexId> stack, finished;
            struct Frame
            {
                VertexId v;
                std::vector<VertexId> next;
                std::size_t i = 0;
            };
            std::vector<Frame> frames;
            std::uint32_t seen = 0;
            const auto enter = [&](VertexId v)
            {
                index[v] = low[v] = seen++;
                stack.push_back(v);
                Frame frame{v, {}};
                each_next(v, [&](VertexId to) { frame.next.push_back(to); });
                frames.push_back(std::move(frame));
            };
            for (VertexId root : outputs)
            {
                if (index[root] != unseen)
                    continue;
                enter(root);
                while (!frames.empty())
                {
                    Frame &frame = frames.back();
                    const VertexId v = frame.v;
                    if (frame.i < frame.next.size())
                    {
                        const VertexId to = frame.next[frame.i++];
                        if (index[to] == unseen)
                            enter(to);
                        else if (out.loop[to] == unseen)
                            low[v] = std::min(low[v], index[to]);
                        continue;
                    }
                    frames.pop_back();
                    if (!frames.empty())
                        low[frames.back().v] = std::min(low[frames.back().v], low[v]);
                    finished.push_back(v);
                    if (low[v] != index[v])
                        continue;
                    while (out.loop[v] == unseen)
                    {
                        out.loop[stack.back()] = v;
                        stack.pop_back();
                    }
                }
            }
            std::ranges::reverse(finished);
            for (std::uint32_t i = 0; i < finished.size(); ++i)
                place[finished[i]] = i;
            for (VertexId v : finished)
            {
                out.levels = std::max(out.levels, out.level[v] + 1);
                each_next(v,
                          [&](VertexId to)
                          {
                              if (place[to] > place[v])
                                  out.level[to] = std::max(out.level[to], out.level[v] + 1);
                          });
            }
            return out;
        }

        // Passes data on through the latches that are open when it comes. Times only
        // get later, and only what they change is worked out again: once, and once
        // more each time round a loop of latches, until nothing changes.
        void borrow(util::Executor *executor)
        {
            pair_latches();
            if (out_.latch_outputs_.empty())
            {
                out_.borrowing_ = Arrivals::Borrowing::done;
                return;
            }
            out_.borrowing_ = Arrivals::Borrowing::values;
            std::vector<VertexId> outputs;
            for (const auto &[v, arcs] : out_.latch_outputs_)
                outputs.push_back(v);
            std::ranges::sort(outputs);
            const Order order = this->order(outputs);
            graph::fill(out_.through_latch_, graph_.vertices().size());
            for (VertexId v = 0; v < graph_.vertices().size(); ++v)
                out_.through_latch_[v] = order.loop[v] != graph::none;
            for (const auto &[v, arcs] : out_.latch_outputs_)
                for (const Arrivals::LatchArc &arc : arcs)
                    out_.through_latch_[graph_.edges()[arc.edge].from] = 1;

            std::vector<std::vector<VertexId>> pending(order.levels);
            std::vector<std::uint8_t> queued(graph_.vertices().size(), 0);
            std::size_t left = 0;
            const auto queue = [&](VertexId v)
            {
                if (queued[v])
                    return;
                queued[v] = 1;
                pending[order.level[v]].push_back(v);
                ++left;
            };
            const auto work_out = [&](VertexId v, std::vector<Worked> &into)
            {
                into.clear();
                NewStates none; // every state has its number by now
                vertex(v, into, none);
            };
            const auto loops = [&](VertexId v)
            {
                return std::ranges::any_of(out_.latch_outputs_.at(v), [&](const Arrivals::LatchArc &arc)
                                           { return order.loop[graph_.edges()[arc.edge].from] == order.loop[v]; });
            };
            for (VertexId v : outputs)
                queue(v);
            std::vector<std::vector<Worked>> values;
            for (int pass = 0; left > 0; ++pass)
                for (std::vector<VertexId> &at_level : pending)
                {
                    if (at_level.empty())
                        continue;
                    std::vector<VertexId> vs = std::move(at_level);
                    at_level.clear();
                    std::ranges::sort(vs);
                    for (VertexId v : vs)
                        queued[v] = 0;
                    left -= vs.size();
                    if (values.size() < vs.size())
                        values.resize(vs.size());
                    // Kept apart until the level is done: around a loop, one may read another.
                    auto body = [&](std::size_t begin, std::size_t end)
                    {
                        for (std::size_t i = begin; i < end; ++i)
                            work_out(vs[i], values[i]);
                    };
                    constexpr std::size_t grain = 64;
                    if (executor && vs.size() > grain)
                        executor->parallel_for(vs.size(), grain, body);
                    else
                        body(0, vs.size());
                    for (std::size_t i = 0; i < vs.size(); ++i)
                    {
                        const VertexId v = vs[i];
                        if (!later(v, values[i]))
                            continue;
                        if (pass >= options_.latch_passes && out_.latch_outputs_.contains(v) && loops(v) && out_.latch_unsettled_.insert(v).second)
                            work_out(v, values[i]);
                        store(v, values[i]);
                        each_next(v, queue);
                    }
                }
            forget_unused();
            out_.borrowing_ = Arrivals::Borrowing::done;
            report_unsettled();
        }

        // Whether some arrival at `v` is later than before, by more than rounding, or
        // varies more (which doesn't grow round a loop: a latch ends it).
        bool later(VertexId v, const std::vector<Worked> &values) const
        {
            constexpr double tolerance = 1e-18;
            for (const Worked &a : values)
                if (const Arrival *old = out_.find(v, a.tag))
                    for (int rf : {rise, fall})
                        if (is_set(a.v[late][rf]) && (a.v[late][rf] > old->v[late][rf] + tolerance || varies_more(a.spread[late][rf], out_.spread(*old, late, rf))))
                            return true;
            return false;
        }
        static bool varies_more(const Spread &a, const Spread &b) { return a.variance > b.variance || a.third > b.third; }
        void store(VertexId v, const std::vector<Worked> &values)
        {
            for (std::size_t i = out_.first_[v]; i < out_.first_[v] + out_.count_[v]; ++i)
                if (const auto it = std::ranges::lower_bound(values, out_.arrivals_[i].tag, {}, &Worked::tag); it != values.end() && it->tag == out_.arrivals_[i].tag)
                    put({&*it, 1}, i);
        }

        // Takes away the places nothing came to.
        void forget_unused()
        {
            for (Arrival &a : out_.arrivals_)
                for (int rf : {rise, fall})
                    if (std::isinf(a.v[late][rf]))
                        a.v[late][rf] = unset;
            const auto empty = [](const Arrival &a) { return !is_set(a.v[0][0]) && !is_set(a.v[0][1]) && !is_set(a.v[1][0]) && !is_set(a.v[1][1]); };
            for (VertexId v = 0; v < out_.count_.size(); ++v)
                if (std::ranges::any_of(out_.at(v), empty))
                {
                    rearrange(v, [&](std::vector<Worked> &here) { std::erase_if(here, empty); });
                    out_.reached_ -= out_.count_[v] == 0;
                }
        }

        void report_unsettled() const
        {
            if (out_.latch_unsettled_.empty())
                return;
            std::set<std::string> pins;
            for (VertexId v : out_.latch_unsettled_)
                for (const Arrivals::LatchArc &arc : out_.latch_outputs_.at(v))
                    pins.insert(n_.pin_name(graph_.vertices()[graph_.edges()[arc.edge].from].pin));
            std::string names;
            std::size_t shown = 0;
            for (auto it = pins.begin(); it != pins.end() && shown < 5; ++it, ++shown)
                names += (shown ? ", " : "") + *it;
            if (pins.size() > shown)
                names += std::format(" and {} more", pins.size() - shown);
            report("STA-SRC-028", util::Severity::warning,
                   std::format("data going round a loop of open latches still gets later after {} passes (latch_max_iterations): at {} it counts as coming when "
                               "the latch closes, which is never too early",
                               options_.latch_passes, names));
        }

        // Gives a level's new states their numbers, in its arrivals too.
        template <typename Kind>
        void number_states(std::span<const VertexId> vs, std::size_t grain, std::vector<std::vector<Kind>> &parts, const std::vector<NewStates> &states)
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

        template <typename Kind>
        void finish(VertexId v, std::vector<Kind> &out)
        {
            const ModeArcs &arcs = *network_.arcs_ptr();
            for (int rf : {rise, fall})
                if (!arcs.makes(v, rf))
                    for (Kind &a : out)
                    {
                        a.v[early][rf] = a.v[late][rf] = unset;
                        if constexpr (has_spread<Kind>)
                            a.spread[early][rf] = a.spread[late][rf] = {};
                    }
            if (const auto it = stops_at_.find(v); it != stops_at_.end())
                for (std::size_t s : it->second)
                    std::erase_if(out,
                                  [&](const Arrival &a)
                                  {
                                      const Tag tag = Arrivals::tag(a.tag);
                                      const std::vector<std::string> &names = out_.stops_[s].clocks;
                                      if (!tag.clock_as_data ||
                                          (!names.empty() && std::ranges::find(names, network_.clocks()[static_cast<std::size_t>(tag.clock)].name) == names.end()))
                                          return false;
                                      out_.stops_[s].used = true;
                                      return true;
                                  });
            if (const Cases *latency = out_.ideal_latency(v))
                for (Kind &a : out)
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
        out->network_ = out->clocks_->network_ptr();
        out->options_ = options;
        util::HeldMessages held;
        const auto done = DataBuilder(root, options, &held, *out).run(executor);
        held.send(messages);
        if (!done)
            return std::unexpected(done.error());
        return out;
    }

    void Arrivals::release(const std::shared_ptr<const Arrivals> &result)
    {
        if (Arrivals *own = util::sole_owner(result))
            own->clocks_.reset();
    }

    Result<std::shared_ptr<const Arrivals>> Arrivals::update(const le::Root &root, std::shared_ptr<const Arrivals> previous, std::shared_ptr<const ClockArrivals> clocks,
                                                             const ArrivalOptions &options, const delaycalc::DelayChanges &delays, const ClockChanges &clock_changes,
                                                             std::size_t full_above, util::Executor *executor, util::MessageLog *messages, ArrivalChanges &changes)
    {
        changes = {};
        if (previous && !delays.full && !clock_changes.full && previous->network_->same_content(clocks->network()) && previous->options_ == options)
        {
            std::shared_ptr<Arrivals> out = util::reuse(std::move(previous));
            const auto before = std::exchange(out->network_, clocks->network_ptr());
            out->clocks_ = clocks;
            util::HeldMessages held;
            const auto done = DataBuilder(root, options, &held, *out).update(*before, delays, clock_changes, full_above, executor, changes);
            if (!done || *done)
                held.send(messages);
            if (!done)
                return std::unexpected(done.error());
            if (*done)
                return out;
        }
        changes = {.full = true, .vertices = {}, .other_tags = {}, .ideal = {}, .worked_out = clocks->network().graph().vertices().size()};
        return run(root, std::move(clocks), options, executor, messages);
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
