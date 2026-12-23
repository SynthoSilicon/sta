#include "search/clock_arrivals.hpp"

#include <algorithm>
#include <limits>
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
        ArrivalBuilder(ClockArrivals &out) : out_(out), network_(*out.network_), delays_(*out.delays_), graph_(network_.graph()) {}

        void run(util::Executor *executor)
        {
            const std::size_t count = network_.clocks().size();
            out_.raw_.resize(count);
            out_.source_latency_.resize(count);
            for (std::size_t c = 0; c < count; ++c)
            {
                out_.raw_[c].assign(network_.points(static_cast<int>(c)).size(), nothing);
                out_.source_latency_[c].assign(network_.clocks()[c].source_latency.size(), Cases{});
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
        ClockArrivals &out_;
        const ClockNetwork &network_;
        const delaycalc::DelayCalc &delays_;
        const graph::TimingGraph &graph_;

        // `from` past an edge, merged into `to`: with the edge's delay, or none
        // in an ideal network.
        void pass(const ClockArrival &from, EdgeId e, bool computed, ClockArrival &to) const
        {
            const delaycalc::EdgeTiming &timing = delays_.edge(e);
            const delaycalc::Transitions t = network_.transitions(e);
            for (int mm : {early, late})
                for (int edge : {rise, fall})
                    for (int i : {rise, fall})
                        for (int o : {rise, fall})
                            if (t.has[i][o])
                                merge(to.v[mm][edge][o], from.v[mm][edge][i] + (computed ? timing.delay[mm][i][o] : 0.0), mm);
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
            std::vector<Cases> &latency = out_.source_latency_[at];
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
            std::vector<ClockArrival> &raw = out_.raw_[at];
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
            struct State
            {
                ClockArrival direct = nothing, registered = nothing;
                bool direct_computed = false, registered_computed = false;
                const ClockPoint *point = nullptr;
            };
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
            const State &end = states.at(path.vertices.back());
            return path.through_register ? end.registered : end.direct;
        }
    };

    std::shared_ptr<const ClockArrivals> ClockArrivals::run(std::shared_ptr<const ClockNetwork> network,
                                                            std::shared_ptr<const delaycalc::DelayCalc> delays, util::Executor *executor)
    {
        auto out = std::make_shared<ClockArrivals>();
        out->network_ = std::move(network);
        out->delays_ = std::move(delays);
        ArrivalBuilder(*out).run(executor);
        return out;
    }

    double ClockArrivals::arrival(int clock, int point, int mm, int edge, int rf) const
    {
        const ClockPoint &p = network_->points(clock)[static_cast<std::size_t>(point)];
        return raw(clock, point, mm, edge, rf) + (p.sink && !p.propagated ? p.latency[mm][rf] : 0.0);
    }

    std::vector<ClockArrivals::Step> ClockArrivals::way(int clock, int point, int mm, int edge, int rf) const
    {
        const auto points = network_->points(clock);
        const graph::TimingGraph &graph = network_->graph();
        std::vector<Step> out;
        while (is_set(raw(clock, point, mm, edge, rf)))
        {
            Step &here = out.emplace_back(Step{point, rf, graph::none});
            const ClockPoint &p = points[static_cast<std::size_t>(point)];
            if (p.source || p.restart)
                break;
            const double value = raw(clock, point, mm, edge, rf);
            int from = -1, from_rf = 0;
            graph.for_each_in(p.vertex,
                              [&](EdgeId e)
                              {
                                  const int u = network_->point(clock, graph.edges()[e].from);
                                  if (from >= 0 || u < 0 || network_->edge_kind(e) != ClockEdge::combinational)
                                      return;
                                  const delaycalc::Transitions t = network_->transitions(e);
                                  const bool computed = points[static_cast<std::size_t>(u)].propagated;
                                  for (int i : {rise, fall})
                                      if (from < 0 && t.has[i][here.rf] &&
                                          raw(clock, u, mm, edge, i) + (computed ? delays_->edge(e).delay[mm][i][here.rf] : 0.0) == value)
                                      {
                                          from = u;
                                          from_rf = i;
                                          here.edge = e;
                                      }
                              });
            if (from < 0)
                break;
            point = from;
            rf = from_rf;
        }
        std::ranges::reverse(out);
        return out;
    }
}
