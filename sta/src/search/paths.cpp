#include "search/paths.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <tuple>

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

        void merge(double &into, double value, int mm)
        {
            if (is_set(value))
                into = !is_set(into) ? value : mm == late ? std::max(into, value) : std::min(into, value);
        }

        class PathFinder
        {
        public:
            PathFinder(const Slacks &slacks, const PathQuery &query, util::Executor *executor)
                : slacks_(slacks), query_(query), data_(slacks.arrivals()), clocks_(data_.clocks()), delays_(*clocks_.delays_ptr()), graph_(data_.graph()),
                  through_(static_cast<int>(query.through.size())), filtered_(query.from || through_ > 0)
            {
                if (filtered_)
                    filter(executor);
            }

            std::vector<TimingPath> run(util::MessageLog *messages)
            {
                std::vector<TimingPath> out;
                if (query_.max_paths == 0 || query_.nworst == 0)
                    return out;
                // (setup first, group) -> its endpoints.
                std::map<std::pair<int, int>, std::vector<Endpoint>> lists;
                VertexId last = graph::none;
                for (const EndpointSlack &e : slacks_.endpoints())
                    if (e.endpoint != last)
                        read_endpoint(last = e.endpoint, lists);
                std::size_t gave_up = 0;
                VertexId example = graph::none;
                for (auto &[key, endpoints] : lists)
                    search(endpoints, out, gave_up, example);
                if (gave_up && messages)
                    messages->report("STA-SRC-026", util::Severity::warning,
                                     std::format("paths are missing: the search gave up on {} endpoint(s) (first {}) after skipping {} paths there that the "
                                                 "query leaves out (-unique_pins, -slack_greater_than); narrow it with -from, -through or -to",
                                                 gave_up, graph_.netlist().pin_name(graph_.vertices()[example].pin), query_.skip_limit));
                return out;
            }

        private:
            // An arrival at a vertex that a path goes back from. `matched`:
            // how many of the -through sets the path has met up to here.
            struct State
            {
                VertexId v;
                TagId tag;
                int mm;
                int rf;
                int matched;
            };
            // One way into a state, and what taking it instead of the best costs.
            struct Way
            {
                Fanin fanin;
                int matched;
                double penalty;
            };
            // A path: another one (`parent`, in Endpoint::taken), but at its
            // step `step`, counted from the endpoint, the way `way`; then the best
            // ways. The best path of a root has no parent.
            struct Candidate
            {
                double slack;
                std::size_t order;
                std::uint32_t root;
                std::uint32_t parent = graph::none;
                std::uint32_t step = 0;
                std::uint32_t way = 0;
                double penalty = 0;

                bool operator>(const Candidate &o) const { return std::tie(slack, order) > std::tie(o.slack, o.order); }
            };
            struct Step
            {
                State state;
                std::vector<Way> ways;
                std::size_t way;
            };
            struct Endpoint
            {
                VertexId vertex;
                std::vector<Check> roots;
                std::priority_queue<Candidate, std::vector<Candidate>, std::greater<>> next;
                std::vector<Candidate> taken;
                std::set<std::vector<VertexId>> pins;
                std::size_t order = 0;
                std::size_t found = 0;
                std::size_t skipped = 0;

                void push(Candidate c)
                {
                    c.order = order++;
                    next.push(c);
                }
                // No more paths from here: gives the memory back.
                void done()
                {
                    next = {};
                    taken = {};
                    pins = {};
                }
            };

            const Slacks &slacks_;
            const PathQuery &query_;
            const Arrivals &data_;
            const ClockArrivals &clocks_;
            const delaycalc::DelayCalc &delays_;
            const graph::TimingGraph &graph_;
            const int through_;
            const bool filtered_;
            // The worst arrival over the paths that match -from and have met
            // `matched` of the -through sets: [arrival][matched].
            struct Value
            {
                double v[2][2] = {{unset, unset}, {unset, unset}};
            };
            std::vector<Value> values_;

            bool wanted(int mm) const { return mm == late ? query_.setup : query_.hold; }

            // The sets met once the path is past `v`. Greedy, so that every path
            // has one count at each of its pins.
            int meet(int matched, VertexId v, int rf) const
            {
                while (matched < through_ && query_.through[static_cast<std::size_t>(matched)].has(v, rf))
                    ++matched;
                return matched;
            }

            Value &value(VertexId v, const Arrival *a, int matched)
            {
                return values_[(data_.first(v) + static_cast<std::size_t>(a - data_.at(v).data())) * static_cast<std::size_t>(through_ + 1) +
                               static_cast<std::size_t>(matched)];
            }
            double arrival(const State &s)
            {
                const Arrival *a = data_.find(s.v, s.tag);
                if (!a || !is_set(a->v[s.mm][s.rf]))
                    return unset;
                return filtered_ ? value(s.v, a, s.matched).v[s.mm][s.rf] : a->v[s.mm][s.rf];
            }

            // Where a way that starts here starts, and the transition there.
            static VertexId start_of(const Fanin &f, VertexId v)
            {
                return f.kind == Fanin::Kind::launch || f.kind == Fanin::Kind::clock ? f.from : v;
            }
            bool starts_from(const Fanin &f, VertexId v) const
            {
                if (!query_.from)
                    return true;
                const Tag tag = Arrivals::tag(f.tag);
                if (query_.from->has_clock(tag.clock, tag.edge) || query_.from->has(start_of(f, v), f.from_rf))
                    return true;
                if (f.kind != Fanin::Kind::clock)
                    return false;
                // A clock that leaves its network as data also starts at its source.
                const auto way = clocks_.way(tag.clock, f.point, f.mm, tag.edge, f.from_rf);
                return !way.empty() && query_.from->has(clocks_.network().points(tag.clock)[static_cast<std::size_t>(way.front().point)].vertex, way.front().rf);
            }

            // Calls fn(fanin, matched before v, matched at v) for every way into
            // `v` that the query lets through, but for data without the arrival.
            template <typename Fn>
            void each_way(VertexId v, Fn fn) const
            {
                data_.for_each_fanin(v,
                                     [&](const Fanin &f)
                                     {
                                         if (!wanted(f.mm))
                                             return;
                                         if (f.kind == Fanin::Kind::data)
                                         {
                                             for (int k = 0; k <= through_; ++k)
                                                 fn(f, k, meet(k, v, f.rf));
                                             return;
                                         }
                                         if (!starts_from(f, v))
                                             return;
                                         const VertexId start = start_of(f, v);
                                         const int k = start == v ? 0 : meet(0, start, f.from_rf);
                                         fn(f, k, meet(k, v, f.rf));
                                     });
            }

            double ideal(VertexId v, int mm, int rf) const
            {
                const Cases *latency = data_.ideal_latency(v);
                return latency ? (*latency)[mm][rf] : 0.0;
            }

            void filter(util::Executor *executor)
            {
                values_.resize(data_.size() * static_cast<std::size_t>(through_ + 1));
                auto vertex = [&](VertexId v)
                {
                    if (data_.at(v).empty())
                        return;
                    each_way(v,
                             [&](const Fanin &f, int before, int here)
                             {
                                 const Arrival *a = data_.find(v, f.tag);
                                 if (!a || !is_set(a->v[f.mm][f.rf]))
                                     return;
                                 const double from = f.kind == Fanin::Kind::data ? arrival({f.from, f.tag, f.mm, f.from_rf, before}) : f.before;
                                 merge(value(v, a, here).v[f.mm][f.rf], from + f.delay + ideal(v, f.mm, f.rf), f.mm);
                             });
                };
                constexpr std::size_t grain = 64;
                for (std::uint32_t level = 0; level < graph_.level_count(); ++level)
                {
                    const auto vs = graph_.level_vertices(level);
                    auto body = [&](std::size_t begin, std::size_t end)
                    {
                        for (std::size_t i = begin; i < end; ++i)
                            vertex(vs[i]);
                    };
                    if (executor && vs.size() > grain)
                        executor->parallel_for(vs.size(), grain, body);
                    else
                        body(0, vs.size());
                }
            }

            void read_endpoint(VertexId v, std::map<std::pair<int, int>, std::vector<Endpoint>> &lists)
            {
                slacks_.for_each_check(v,
                                       [&](const Check &check)
                                       {
                                           if (!wanted(check.mm) || (!query_.groups.empty() && std::ranges::find(query_.groups, check.group) == query_.groups.end()))
                                               return;
                                           if (query_.to && !query_.to->has(v, check.rf) && !query_.to->has_clock(check.clock, check.clock_edge))
                                               return;
                                           Check root = check;
                                           root.arrival = arrival({v, check.launch, check.mm, check.rf, through_});
                                           if (!is_set(root.arrival))
                                               return;
                                           std::vector<Endpoint> &list = lists[{check.mm == late ? 0 : 1, check.group}];
                                           if (list.empty() || list.back().vertex != v)
                                               list.emplace_back().vertex = v;
                                           // Of a cell's checks of one kind (one per
                                           // condition), a path meets the tightest.
                                           auto key = [](const Check &c) { return std::tuple(c.launch, c.rf, c.kind, c.clock, c.clock_edge); };
                                           std::vector<Check> &roots = list.back().roots;
                                           const auto same = std::ranges::find(roots, key(root), key);
                                           if (same == roots.end())
                                               roots.push_back(root);
                                           else if (root.slack() < same->slack())
                                               *same = root;
                                       });
            }

            // Every way into a state, in a fixed order, and the best one's place.
            std::pair<std::vector<Way>, std::size_t> ways(const State &s)
            {
                std::vector<Way> out;
                std::size_t best = 0;
                const double worst = arrival(s);
                each_way(s.v,
                         [&](const Fanin &f, int before, int here)
                         {
                             if (f.tag != s.tag || f.mm != s.mm || f.rf != s.rf || here != s.matched)
                                 return;
                             const double from = f.kind == Fanin::Kind::data ? arrival({f.from, f.tag, f.mm, f.from_rf, before}) : f.before;
                             if (!is_set(from))
                                 return;
                             out.push_back({f, before, std::abs(worst - (from + f.delay + ideal(s.v, s.mm, s.rf)))});
                             if (out.back().penalty < out[best].penalty)
                                 best = out.size() - 1;
                         });
                return {std::move(out), best};
            }

            // The steps of a candidate, from the endpoint back.
            std::vector<Step> steps(const Endpoint &e, const Candidate &c)
            {
                std::vector<const Candidate *> turns;
                for (const Candidate *p = &c; p->parent != graph::none; p = &e.taken[p->parent])
                    turns.push_back(p);
                const Check &root = e.roots[c.root];
                State state{e.vertex, root.launch, root.mm, root.rf, through_};
                std::vector<Step> out;
                while (true)
                {
                    auto [all, way] = ways(state);
                    if (!turns.empty() && turns.back()->step == out.size())
                    {
                        way = turns.back()->way;
                        turns.pop_back();
                    }
                    const Way next = all[way];
                    out.push_back({state, std::move(all), way});
                    if (next.fanin.kind != Fanin::Kind::data)
                        return out;
                    state = {next.fanin.from, state.tag, state.mm, next.fanin.from_rf, next.matched};
                }
            }

            void search(std::vector<Endpoint> &endpoints, std::vector<TimingPath> &out, std::size_t &gave_up, VertexId &example)
            {
                // The endpoints by their next path's slack; ties in vertex order.
                using Entry = std::pair<double, std::size_t>;
                std::priority_queue<Entry, std::vector<Entry>, std::greater<>> heap;
                for (std::size_t i = 0; i < endpoints.size(); ++i)
                {
                    Endpoint &e = endpoints[i];
                    for (std::uint32_t r = 0; r < e.roots.size(); ++r)
                        e.push({.slack = e.roots[r].slack(), .order = 0, .root = r});
                    heap.push({e.next.top().slack, i});
                }
                const std::size_t first = out.size();
                while (!heap.empty() && out.size() - first < query_.max_paths)
                {
                    const auto [slack, i] = heap.top();
                    if (query_.slack_lesser_than && !(slack < *query_.slack_lesser_than))
                        break;
                    heap.pop();
                    Endpoint &e = endpoints[i];
                    const Candidate c = e.next.top();
                    e.next.pop();
                    const std::vector<Step> back = steps(e, c);
                    if (accept(e, c, back))
                    {
                        out.push_back(path(e.roots[c.root], back));
                        if (++e.found == query_.nworst)
                        {
                            e.done();
                            continue;
                        }
                    }
                    else
                        ++e.skipped;
                    // Each way not taken before this path's own turn starts
                    // another path: every path comes up once.
                    const auto taken = static_cast<std::uint32_t>(e.taken.size());
                    e.taken.push_back(c);
                    for (std::size_t s = c.parent == graph::none ? 0 : c.step + 1; s < back.size(); ++s)
                        for (std::size_t w = 0; w < back[s].ways.size(); ++w)
                            if (w != back[s].way)
                            {
                                const double penalty = c.penalty + back[s].ways[w].penalty;
                                e.push({.slack = e.roots[c.root].slack() + penalty,
                                        .order = 0,
                                        .root = c.root,
                                        .parent = taken,
                                        .step = static_cast<std::uint32_t>(s),
                                        .way = static_cast<std::uint32_t>(w),
                                        .penalty = penalty});
                            }
                    if (e.next.empty() || (query_.slack_lesser_than && !(e.next.top().slack < *query_.slack_lesser_than)))
                        e.done();
                    else if (e.skipped >= query_.skip_limit)
                    {
                        e.done();
                        if (gave_up++ == 0)
                            example = e.vertex;
                    }
                    else
                        heap.push({e.next.top().slack, i});
                }
                // Adding a path up can round differently from its place in the search.
                std::stable_sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(),
                                 [](const TimingPath &a, const TimingPath &b) { return a.slack() < b.slack(); });
            }

            bool accept(Endpoint &e, const Candidate &c, const std::vector<Step> &back)
            {
                if (query_.slack_greater_than && !(c.slack > *query_.slack_greater_than))
                    return false;
                if (!query_.unique_pins)
                    return true;
                std::vector<VertexId> pins;
                for (const Step &s : back)
                    pins.push_back(s.state.v);
                const VertexId start = start_of(back.back().ways[back.back().way].fanin, back.back().state.v);
                if (start != pins.back())
                    pins.push_back(start);
                return e.pins.insert(std::move(pins)).second;
            }

            PathPoint point(VertexId v, int mm, int rf, EdgeId edge, double arrival, double before) const
            {
                PathPoint out{.vertex = v, .rf = rf, .edge = edge, .arrival = arrival, .incr = arrival - before, .slew = delays_.slew(v, mm, rf)};
                const graph::Vertex &vertex = graph_.vertices()[v];
                if (const Index net = graph_.netlist().pins()[vertex.pin].net; vertex.drives && net != netlist::none)
                {
                    out.capacitance = delays_.load(v, mm, rf);
                    out.fanout = delays_.fanout(net);
                }
                if (edge != graph::none && graph_.edges()[edge].kind == graph::EdgeKind::net)
                    out.rc = delays_.has_rc(graph_.netlist().pins()[vertex.pin].net, mm);
                return out;
            }

            // A clock's way to one of its points, whose own arrival is `last`.
            std::vector<PathPoint> clock_way(int clock, int at, int mm, int edge, int rf, double last) const
            {
                std::vector<PathPoint> out;
                double before = 0;
                for (const ClockArrivals::Step &s : clocks_.way(clock, at, mm, edge, rf))
                {
                    const double arrival = s.point == at ? last : clocks_.raw(clock, s.point, mm, edge, s.rf);
                    const VertexId v = clocks_.network().points(clock)[static_cast<std::size_t>(s.point)].vertex;
                    out.push_back(point(v, mm, s.rf, s.edge, arrival, before));
                    before = arrival;
                }
                return out;
            }

            ClockOrigin origin(int clock, const std::vector<PathPoint> &way, int mm, int edge) const
            {
                ClockOrigin out;
                if (way.empty())
                    return out;
                const ClockNetwork &network = clocks_.network();
                for (const PathPoint &p : way)
                    out.propagated |= network.points(clock)[static_cast<std::size_t>(network.point(clock, p.vertex))].propagated;
                const int source = clocks_.source_index(clock, way.front().vertex);
                if (source < 0)
                {
                    out.latency = way.front().arrival;
                    return out;
                }
                out.latency = clocks_.source_latency(clock, static_cast<std::size_t>(source), mm, edge);
                const auto master = clocks_.source_way(clock, static_cast<std::size_t>(source), mm, edge);
                out.master_latency = master.latency;
                double before = 0;
                for (const ClockArrivals::SourceStep &s : master.steps)
                {
                    out.master.push_back(point(s.vertex, mm, s.rf, s.edge, s.arrival, before));
                    before = s.arrival;
                }
                return out;
            }

            TimingPath path(const Check &root, const std::vector<Step> &back) const
            {
                TimingPath out;
                out.check = root;
                const State &first = back.back().state;
                const Fanin &start = back.back().ways[back.back().way].fanin;
                const Tag tag = Arrivals::tag(root.launch);
                out.start = start.kind;
                double arrival = 0;
                if (start.kind == Fanin::Kind::launch || start.kind == Fanin::Kind::clock)
                {
                    out.points.push_back(point(start.from, first.mm, start.from_rf, graph::none, start.before, 0));
                    arrival = start.before;
                }
                if (start.kind == Fanin::Kind::start)
                {
                    out.input_reference = start.reference;
                    out.input_external = start.external;
                }
                else
                {
                    out.launch_clock = clock_way(tag.clock, start.point, first.mm, tag.edge, start.from_rf, start.before);
                    out.launch_origin = origin(tag.clock, out.launch_clock, first.mm, tag.edge);
                }
                for (auto s = back.rbegin(); s != back.rend(); ++s)
                {
                    const Fanin &f = s->ways[s->way].fanin;
                    const State &here = s->state;
                    const double from = f.kind == Fanin::Kind::data ? arrival : f.before;
                    const double next = from + f.delay + ideal(here.v, here.mm, here.rf);
                    out.points.push_back(point(here.v, here.mm, here.rf, f.edge, next, arrival));
                    arrival = next;
                }
                out.check.arrival = arrival;
                if (root.clock_vertex != graph::none)
                {
                    out.capture_clock = clock_way(root.clock, clocks_.network().point(root.clock, root.clock_vertex), 1 - root.mm, root.clock_edge, root.clock_rf,
                                                  root.clock_arrival);
                    out.capture_origin = origin(root.clock, out.capture_clock, 1 - root.mm, root.clock_edge);
                }
                return out;
            }
        };
    }

    PointSet PointSet::of(const ClockNetwork &network, const sdc::CompiledTargets &targets, le::StaRiseFall rf)
    {
        const std::uint8_t mask = rf == le::StaRiseFall::BOTH ? 3 : rf == le::StaRiseFall::RISE ? 1u << rise : 1u << fall;
        const graph::TimingGraph &graph = network.graph();
        const netlist::FlatNetlist &n = graph.netlist();
        PointSet out;
        auto pin = [&](Index p)
        {
            out.vertices.resize(graph.vertices().size());
            out.vertices[graph.vertex(p, false)] |= mask;
            out.vertices[graph.vertex(p, true)] |= mask;
        };
        for (Index p : targets.pins)
            pin(p);
        for (Index i : targets.instances)
            for (Index k = 0; k < n.instances()[i].pin_count; ++k)
                pin(n.instances()[i].first_pin + k);
        for (Index net : targets.nets)
            for (Index p : n.nets()[net].pins)
                pin(p);
        for (const std::string &name : targets.clocks)
            if (const int c = network.clock(name); c >= 0)
            {
                out.clocks.resize(network.clocks().size());
                out.clocks[static_cast<std::size_t>(c)] |= mask;
            }
        return out;
    }

    std::vector<TimingPath> find_paths(const Slacks &slacks, const PathQuery &query, util::Executor *executor, util::MessageLog *messages)
    {
        return PathFinder(slacks, query, executor).run(messages);
    }
}
