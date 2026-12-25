#include "search/clock_arrivals.hpp"

#include "util/reuse.hpp"
#include "util/same_bits.hpp"

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <unordered_set>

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

        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        bool is_set(double v) { return v == v; }

        constexpr ClockArrival nothing{{{{unset, unset}, {unset, unset}}, {{unset, unset}, {unset, unset}}}};

        void merge(double &into, double value, int mm)
        {
            if (!is_set(value))
                return;
            into = !is_set(into) ? value : mm == late ? std::max(into, value) : std::min(into, value);
        }
    }

    class ArrivalBuilder
    {
    public:
        explicit ArrivalBuilder(ClockArrivals &out) : ArrivalBuilder(static_cast<const ClockArrivals &>(out)) { write_ = &out; }
        // Only to follow ways that were worked out.
        explicit ArrivalBuilder(const ClockArrivals &out) : out_(out), network_(*out.network_), delays_(*out.delays_), graph_(network_.graph()) {}

        void run(util::Executor *executor)
        {
            const std::size_t count = network_.clocks().size();
            write_->raw_.resize(count);
            write_->source_latency_.resize(count);
            for (std::size_t c = 0; c < count; ++c)
            {
                write_->raw_[c].assign(network_.points(static_cast<int>(c)).size(), nothing);
                write_->source_latency_[c].assign(network_.clocks()[c].source_latency.size(), Cases{});
            }
            // A generated clock reads its master's arrivals: rank by rank.
            for (const std::vector<int> &rank : network_.ranks())
            {
                auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t i = begin; i < end; ++i)
                        clock(rank[i]);
                };
                if (executor)
                    executor->parallel_for(rank.size(), 1, body);
                else
                    body(0, rank.size());
            }
        }

    private:
        const ClockArrivals &out_;
        ClockArrivals *write_ = nullptr;
        const ClockNetwork &network_;
        const delaycalc::DelayCalc &delays_;
        const graph::TimingGraph &graph_;

        // `from` past an edge, merged into `to`: with the edge's delay, or none
        // in an ideal network.
        void pass(const ClockArrival &from, EdgeId e, bool computed, ClockArrival &to) const
        {
            const delaycalc::Transitions t = network_.transitions(e);
            for (int mm : {early, late})
                for (int edge : {rise, fall})
                    for (int i : {rise, fall})
                        for (int o : {rise, fall})
                            if (t.has[i][o])
                                merge(to.v[mm][edge][o], from.v[mm][edge][i] + (computed ? out_.clock_delay(e, mm, i, o) : 0.0), mm);
        }

        static void keep(ClockArrival &a, const ClockPoint &p)
        {
            for (int mm : {early, late})
                for (int edge : {rise, fall})
                    for (int rf : {rise, fall})
                        if (!p.reaches(edge, rf))
                            a.v[mm][edge][rf] = unset;
        }

        void clock(int c)
        {
            const std::size_t at = static_cast<std::size_t>(c);
            const Clock &clock = network_.clocks()[at];
            std::vector<Cases> &latency = write_->source_latency_[at];
            for (std::size_t k = 0; k < latency.size(); ++k)
            {
                const Cases derived = clock.generated ? generated_latency(clock, k) : Cases{};
                for (int mm : {early, late})
                    for (int edge : {rise, fall})
                    {
                        const double given = clock.source_latency[k][mm][edge];
                        latency[k][mm][edge] = is_set(given) ? given : derived[mm][edge];
                    }
            }
            const auto points = network_.points(c);
            std::vector<ClockArrival> &raw = write_->raw_[at];
            for (std::size_t i = 0; i < points.size(); ++i)
            {
                const ClockPoint &p = points[i];
                if (p.source || p.restart)
                {
                    // At a source its own latency; where a pin's network
                    // latency starts again, the worst source's.
                    for (std::size_t k = 0; k < clock.sources.size(); ++k)
                        if (!p.source || clock.sources[k] == p.vertex)
                            for (int mm : {early, late})
                                for (int edge : {rise, fall})
                                    for (int rf : {rise, fall})
                                        merge(raw[i].v[mm][edge][rf], latency[k][mm][edge], mm);
                    if (p.source && p.propagated && !clock.generated)
                        add_drive(clock, p.vertex, raw[i]);
                }
                else
                    graph_.for_each_in(p.vertex,
                                       [&](EdgeId e)
                                       {
                                           const int from = network_.point(c, graph_.edges()[e].from);
                                           if (from >= 0 && network_.edge_kind(e) == ClockEdge::combinational)
                                               pass(raw[static_cast<std::size_t>(from)], e, points[static_cast<std::size_t>(from)].propagated, raw[i]);
                                       });
                keep(raw[i], p);
            }
        }

        // An input port's driving cell or drive resistance (plan §5.7.2):
        // the one set for this clock edge, else the one set for any.
        void add_drive(const Clock &clock, VertexId v, ClockArrival &a) const
        {
            const netlist::Index port = graph_.vertices()[v].pin;
            if (!graph_.netlist().pins()[port].is_port())
                return;
            for (int edge : {rise, fall})
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        a.v[mm][edge][rf] += delays_.drive_delay(port, clock.name, edge == fall, mm, rf);
        }

        // The ideal network latency where a clock enters a register.
        static void add_network_latency(ClockArrival &a, const ClockPoint &p)
        {
            for (int mm : {early, late})
                for (int edge : {rise, fall})
                    for (int rf : {rise, fall})
                        a.v[mm][edge][rf] += p.latency[mm][rf];
        }

        // When the master's edges get to a generated clock's source `k`: the
        // master's arrival at the -source pin, plus the way from there.
        Cases generated_latency(const Clock &clock, std::size_t k) const
        {
            if (k >= clock.paths.size())
                return {}; // its source is no longer in the design (STA-SRC-010)
            const SourcePath &path = clock.paths[k];
            const int m = clock.master;
            const auto points = network_.points(m);
            const auto &raw = out_.raw_[static_cast<std::size_t>(m)];
            ClockArrival arrival = nothing;
            if (path.vertices.empty())
            {
                const int at = clock.master_vertex == graph::none ? -1 : network_.point(m, clock.master_vertex);
                if (at < 0)
                    return {}; // STA-SRC-004
                arrival = raw[static_cast<std::size_t>(at)];
                if (const ClockPoint &p = points[static_cast<std::size_t>(at)]; p.sink && !p.propagated)
                    add_network_latency(arrival, p);
            }
            else
                arrival = along(path, m);
            Cases out{};
            for (int mm : {early, late})
                for (int edge : {rise, fall})
                {
                    double worst = unset;
                    for (int from : {rise, fall})
                        for (int rf : {rise, fall})
                            if (path.launch[edge] & reach_bit(from, rf))
                                merge(worst, arrival.v[mm][from][rf], mm);
                    out[mm][edge] = is_set(worst) ? worst : 0.0;
                }
            return out;
        }

        // The master's arrival at the end of a path. Up to the first register
        // it is the master's own; after one, delays go on being computed if
        // the master's clock was propagated there. An ideal master's network
        // latency counts where it enters the register.
        ClockArrival along(const SourcePath &path, int master) const
        {
            const auto all = states(path, master);
            const State &end = all.at(path.vertices.back());
            return path.through_register ? end.registered : end.direct;
        }

        struct State
        {
            ClockArrival direct = nothing, registered = nothing;
            bool direct_computed = false, registered_computed = false;
            const ClockPoint *point = nullptr;
        };
        std::unordered_map<VertexId, State> states(const SourcePath &path, int master) const
        {
            const auto points = network_.points(master);
            const auto &raw = out_.raw_[static_cast<std::size_t>(master)];
            std::unordered_map<VertexId, State> states;
            for (VertexId v : path.vertices)
            {
                State s;
                if (const int at = network_.point(master, v); at >= 0)
                {
                    s.point = &points[static_cast<std::size_t>(at)];
                    s.direct = raw[static_cast<std::size_t>(at)];
                    s.direct_computed = s.point->propagated;
                }
                if (v != path.vertices.front())
                    graph_.for_each_in(v,
                                       [&](EdgeId e)
                                       {
                                           const auto found = states.find(graph_.edges()[e].from);
                                           if (found == states.end())
                                               return;
                                           const State &u = found->second;
                                           switch (network_.edge_kind(e))
                                           {
                                           case ClockEdge::none:
                                           case ClockEdge::preset_clear:
                                               return;
                                           case ClockEdge::combinational:
                                               // Only the end isn't a point of the master's.
                                               if (!s.point && v == path.vertices.back())
                                                   pass(u.direct, e, u.direct_computed, s.direct);
                                               pass(u.registered, e, u.registered_computed, s.registered);
                                               s.registered_computed = s.registered_computed || u.registered_computed;
                                               return;
                                           case ClockEdge::sequential:
                                               if (!path.through_register)
                                                   return;
                                               ClockArrival entering = u.direct;
                                               if (u.point && !u.direct_computed)
                                                   add_network_latency(entering, *u.point);
                                               pass(entering, e, u.direct_computed, s.registered);
                                               pass(u.registered, e, u.registered_computed, s.registered);
                                               s.registered_computed = s.registered_computed || u.direct_computed || u.registered_computed;
                                               return;
                                           }
                                       });
                states.emplace(v, s);
            }
            return states;
        }

    public:
        // The way behind generated_latency(), found again from the end back: at
        // each pin the way in whose sum is the arrival kept there.
        ClockArrivals::SourceWay source_way(int c, std::size_t k, int mm, int edge) const
        {
            using Step = ClockArrivals::SourceStep;
            const Clock &clock = network_.clocks()[static_cast<std::size_t>(c)];
            if (!clock.valid || !clock.generated || clock.master < 0 || k >= clock.paths.size() || is_set(clock.source_latency[k][mm][edge]))
                return {};
            const SourcePath &path = clock.paths[k];
            const int m = clock.master;
            const auto points = network_.points(m);
            // The master's edge and the transition that make this edge.
            auto launching = [&](const ClockArrival &arrival, int &from, int &rf)
            {
                double worst = unset;
                for (int f : {rise, fall})
                    for (int r : {rise, fall})
                        if (const double v = arrival.v[mm][f][r]; path.launch[edge] & reach_bit(f, r))
                            if (is_set(v) && (!is_set(worst) || (mm == late ? v > worst : v < worst)))
                            {
                                worst = v;
                                from = f;
                                rf = r;
                            }
                return is_set(worst);
            };
            std::vector<Step> back;
            int from = 0, rf = 0, at = -1;
            double entering = unset; // the master's arrival at `at`
            if (path.vertices.empty())
            {
                at = clock.master_vertex == graph::none ? -1 : network_.point(m, clock.master_vertex);
                if (at < 0)
                    return {};
                ClockArrival arrival = out_.raw_[static_cast<std::size_t>(m)][static_cast<std::size_t>(at)];
                if (const ClockPoint &p = points[static_cast<std::size_t>(at)]; p.sink && !p.propagated)
                    add_network_latency(arrival, p);
                if (!launching(arrival, from, rf))
                    return {};
                entering = arrival.v[mm][from][rf];
                // No way is known from the -source pin on: it jumps.
                back.push_back({clock.sources[k], edge, graph::none, entering, m, -1, from});
            }
            else
            {
                const auto all = states(path, m);
                VertexId v = path.vertices.back();
                bool registered = path.through_register;
                if (!launching(registered ? all.at(v).registered : all.at(v).direct, from, rf))
                    return {};
                double value = (registered ? all.at(v).registered : all.at(v).direct).v[mm][from][rf];
                while (registered || !all.at(v).point)
                {
                    bool found = false;
                    Step step{v, rf, graph::none, value, m, -1, from};
                    graph_.for_each_in(v,
                                       [&](EdgeId e)
                                       {
                                           const auto it = all.find(graph_.edges()[e].from);
                                           const ClockEdge kind = network_.edge_kind(e);
                                           if (found || it == all.end() || kind == ClockEdge::none || kind == ClockEdge::preset_clear ||
                                               (kind == ClockEdge::sequential && !registered))
                                               return;
                                           const State &u = it->second;
                                           const delaycalc::Transitions t = network_.transitions(e);
                                           auto through = [&](const ClockArrival &a, bool computed, bool next_registered)
                                           {
                                               for (int i : {rise, fall})
                                                   if (!found && t.has[i][step.rf] &&
                                                       a.v[mm][from][i] + (computed ? out_.clock_delay(e, mm, i, step.rf) : 0.0) == step.arrival)
                                                   {
                                                       found = true;
                                                       step.edge = e;
                                                       v = it->first;
                                                       rf = i;
                                                       value = a.v[mm][from][i];
                                                       registered = next_registered;
                                                   }
                                           };
                                           if (registered)
                                               through(u.registered, u.registered_computed, true);
                                           if (kind == ClockEdge::sequential || !registered)
                                           {
                                               ClockArrival a = u.direct;
                                               if (kind == ClockEdge::sequential && u.point && !u.direct_computed)
                                                   add_network_latency(a, *u.point);
                                               through(a, u.direct_computed, false);
                                           }
                                       });
                    if (!found)
                        return {};
                    back.push_back(step);
                }
                at = network_.point(m, v);
                entering = value;
            }
            const double network = entering - out_.raw(m, at, mm, from, rf);
            // The rest is the master's own network, after its own source.
            ClockArrivals::SourceWay out;
            const auto way = out_.way(m, at, mm, from, rf);
            if (way.empty())
                return {};
            const VertexId first = points[static_cast<std::size_t>(way.front().point)].vertex;
            const double start = way.front().point == at ? entering : out_.raw(m, way.front().point, mm, from, way.front().rf);
            const int source = out_.source_index(m, first);
            out.latency = source >= 0 ? out_.source_latency(m, static_cast<std::size_t>(source), mm, from) : start;
            if (source >= 0)
                if (ClockArrivals::SourceWay master = source_way(m, static_cast<std::size_t>(source), mm, from); !master.steps.empty())
                {
                    out = std::move(master);
                    out.steps.back().rf = way.front().rf;
                    out.steps.back().arrival = start;
                    out.steps.back().clock = m;
                    out.steps.back().point = way.front().point;
                    out.steps.back().clock_edge = from;
                }
            if (out.steps.empty())
                out.steps.push_back({first, way.front().rf, graph::none, start, m, way.front().point, from});
            for (std::size_t i = 1; i < way.size(); ++i)
                out.steps.push_back({points[static_cast<std::size_t>(way[i].point)].vertex, way[i].rf, way[i].edge,
                                     way[i].point == at ? entering : out_.raw(m, way[i].point, mm, from, way[i].rf), m, way[i].point, from});
            // The way ends at `at`; a master's own steps can have some there too.
            out.steps.back().network_latency += network;
            // The master's -source pin can be the generated clock's own source.
            for (auto s = back.rbegin(); s != back.rend(); ++s)
                if (s->vertex != out.steps.back().vertex)
                    out.steps.push_back(*s);
            return out;
        }
    };

    std::shared_ptr<const ClockArrivals> ClockArrivals::run(std::shared_ptr<const ClockNetwork> network,
                                                            std::shared_ptr<const delaycalc::DelayCalc> delays,
                                                            std::shared_ptr<const Derates> derates, util::Executor *executor)
    {
        auto out = std::make_shared<ClockArrivals>();
        out->network_ = std::move(network);
        out->delays_ = std::move(delays);
        out->derates_ = std::move(derates);
        ArrivalBuilder(*out).run(executor);
        return out;
    }

    void ClockArrivals::release(const std::shared_ptr<const ClockArrivals> &result)
    {
        if (ClockArrivals *own = util::sole_owner(result))
            own->delays_.reset();
    }

    std::shared_ptr<const ClockArrivals> ClockArrivals::update(std::shared_ptr<const ClockArrivals> previous, std::shared_ptr<const ClockNetwork> network,
                                                               std::shared_ptr<const delaycalc::DelayCalc> delays, std::shared_ptr<const Derates> derates,
                                                               const delaycalc::DelayChanges &changed, util::Executor *executor, ClockChanges &changes)
    {
        changes = {};
        if (changed.full || !previous || !previous->network_->same_content(*network) ||
            (previous->derates_ != derates && !previous->derates_->same_as(*derates, changed.graph)))
        {
            changes.full = changes.ways = true;
            return run(std::move(network), std::move(delays), std::move(derates), executor);
        }
        // Pins on the way to a generated clock's source, past a register too.
        std::unordered_set<VertexId> ways;
        for (const Clock &clock : network->clocks())
            for (const SourcePath &path : clock.paths)
                ways.insert(path.vertices.begin(), path.vertices.end());
        const auto on_way = [&](VertexId v) { return !network->at(v).empty() || ways.contains(v); };
        const graph::TimingGraph &graph = network->graph();
        const bool again = std::ranges::any_of(changed.graph.other_edges, [&](EdgeId e) { return on_way(graph.edges()[e].to); }) ||
                           std::ranges::any_of(changed.edges, [&](EdgeId e) { return on_way(graph.edges()[e].from) && on_way(graph.edges()[e].to); }) ||
                           std::ranges::any_of(changed.ports, [&](netlist::Index port) { return network->is_clock_source(graph.vertex(port, true)); });
        std::shared_ptr<ClockArrivals> out = util::reuse(std::move(previous));
        out->network_ = std::move(network);
        out->delays_ = std::move(delays);
        out->derates_ = std::move(derates);
        if (!again)
            return out;
        changes.ways = true;
        const auto before = std::exchange(out->raw_, {});
        out->source_latency_.clear();
        ArrivalBuilder(*out).run(executor);
        for (std::size_t c = 0; c < before.size(); ++c)
            for (std::size_t p = 0; p < before[c].size(); ++p)
                if (!util::same_bits(before[c][p].v, out->raw_[c][p].v))
                    changes.vertices.push_back(out->network_->points(static_cast<int>(c))[p].vertex);
        std::ranges::sort(changes.vertices);
        const auto rest = std::ranges::unique(changes.vertices);
        changes.vertices.erase(rest.begin(), rest.end());
        return out;
    }

    double ClockArrivals::arrival(int clock, int point, int mm, int edge, int rf) const
    {
        const ClockPoint &p = network_->points(clock)[static_cast<std::size_t>(point)];
        return raw(clock, point, mm, edge, rf) + (p.sink && !p.propagated ? p.latency[mm][rf] : 0.0);
    }

    ClockArrivals::Step ClockArrivals::before(int clock, int point, int mm, int edge, int rf) const
    {
        Step out;
        const auto points = network_->points(clock);
        const graph::TimingGraph &graph = network_->graph();
        const ClockPoint &p = points[static_cast<std::size_t>(point)];
        const double value = raw(clock, point, mm, edge, rf);
        if (!is_set(value) || p.source || p.restart)
            return out;
        graph.for_each_in(p.vertex,
                          [&](EdgeId e)
                          {
                              const int u = out.point >= 0 ? -1 : network_->point(clock, graph.edges()[e].from);
                              if (u < 0 || network_->edge_kind(e) != ClockEdge::combinational)
                                  return;
                              const delaycalc::Transitions t = network_->transitions(e);
                              const bool computed = points[static_cast<std::size_t>(u)].propagated;
                              for (int i : {rise, fall})
                                  if (out.point < 0 && t.has[i][rf] && raw(clock, u, mm, edge, i) + (computed ? clock_delay(e, mm, i, rf) : 0.0) == value)
                                      out = {u, i, e};
                          });
        return out;
    }

    std::vector<ClockArrivals::Step> ClockArrivals::way(int clock, int point, int mm, int edge, int rf) const
    {
        std::vector<Step> out;
        if (!is_set(raw(clock, point, mm, edge, rf)))
            return out;
        out.push_back({point, rf, graph::none});
        for (Step from = before(clock, point, mm, edge, rf); from.point >= 0; from = before(clock, from.point, mm, edge, from.rf))
        {
            out.back().edge = from.edge;
            out.push_back({from.point, from.rf, graph::none});
        }
        std::ranges::reverse(out);
        return out;
    }

    ClockArrivals::SourceWay ClockArrivals::source_way(int clock, std::size_t source, int mm, int edge) const
    {
        return ArrivalBuilder(*this).source_way(clock, source, mm, edge);
    }

    int ClockArrivals::source_index(int clock, graph::VertexId v) const
    {
        const auto &sources = network_->clocks()[static_cast<std::size_t>(clock)].sources;
        const auto it = std::ranges::find(sources, v);
        return it == sources.end() ? -1 : static_cast<int>(it - sources.begin());
    }
}
