#include "search/paths.hpp"

#include <algorithm>
#include <cmath>
#include <format>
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
                Lists lists;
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
                                                 "query leaves out (-distinct_routes, -slack_above); narrow it with -from, -through or -to",
                                                 gave_up, graph_.netlist().pin_name(graph_.vertices()[example].pin), query_.skip_limit));
                return out;
            }

            PulseWays pulse(const PulseCheck &c) const
            {
                PulseWays out;
                // A pulse is shortest, and a skew longest, with its ends apart like this.
                const int start_mm = c.kind == PulseKind::skew ? early : late, end_mm = 1 - start_mm;
                if (c.start.point >= 0)
                {
                    out.start = clock_way(c.clock, c.start.point, start_mm, c.start.edge, c.start.rf, c.opens);
                    out.start_origin = origin(c.clock, out.start, start_mm, c.start.edge);
                }
                if (c.end.point >= 0)
                {
                    out.end = clock_way(c.clock, c.end.point, end_mm, c.end.edge, c.end.rf, c.closes);
                    out.end_origin = origin(c.clock, out.end, end_mm, c.end.edge);
                }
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
            // An arrival on some path to a root.
            struct StateHash
            {
                std::size_t operator()(const std::tuple<VertexId, TagId, int, int> &s) const
                {
                    const auto &[v, tag, rf, matched] = s;
                    std::size_t h = v;
                    for (const std::uint64_t x : {static_cast<std::uint64_t>(tag), static_cast<std::uint64_t>(4 * matched + rf)})
                        h = (h ^ x) * 0x9E3779B97F4A7C15ull, h ^= h >> 32;
                    return h;
                }
            };
            using Arrived = std::unordered_map<std::tuple<VertexId, TagId, int, int>, double, StateHash>;
            struct Root
            {
                Check check;
                // Checks of one kind at another clock pin: a path has its tightest.
                std::vector<Check> others;
                // What each start gets back, by check; empty for none.
                std::vector<Slacks::Credits> credits;
                // The worst arrivals behind the root, less what their paths get back.
                Arrived arrived;
            };
            struct Endpoint
            {
                VertexId vertex;
                std::vector<Root> roots;
                // Its paths' slack has their credit; until then it is a lower bound.
                bool credited = false;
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
                    roots = {};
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
            VertexId start_of(const Fanin &f, VertexId v) const
            {
                if (f.kind == Fanin::Kind::borrow)
                    return graph_.edges()[f.edge].from;
                return f.kind == Fanin::Kind::launch || f.kind == Fanin::Kind::clock ? f.from : v;
            }
            bool starts_from(const Fanin &f, VertexId v) const
            {
                if (!query_.from)
                    return true;
                const Tag tag = Arrivals::tag(f.tag);
                // (A latch's paths start at its enable, borrowed time or not.)
                if (query_.from->has_clock(tag.clock, tag.edge) || query_.from->has(f.kind == Fanin::Kind::borrow ? f.from : start_of(f, v), f.from_rf))
                    return true;
                if (f.kind != Fanin::Kind::clock)
                    return false;
                // A clock that leaves its network as data also starts at its source.
                const auto way = clocks_.way(tag.clock, f.point, f.mm, tag.edge, f.from_rf);
                return !way.empty() && query_.from->has(clocks_.network().points(tag.clock)[static_cast<std::size_t>(way.front().point)].vertex, way.front().rf);
            }
            // -from names the output `v` a register launches this path through.
            bool starts_through(const Fanin &f, VertexId v) const { return query_.from && (f.kind == Fanin::Kind::launch || f.kind == Fanin::Kind::borrow) && query_.from->has_output(v, f.rf); }

            // Calls fn(fanin, matched before v, matched at v) for every way into
            // `v` that the query lets through, but for data without the arrival.
            // `mm`, `rf`: only for these arrivals (-1: all).
            template <typename Fn>
            void each_way(VertexId v, Fn fn, int mm = -1, int rf = -1) const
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
                                         const bool at_start = starts_from(f, v);
                                         if (!at_start && !starts_through(f, v))
                                             return;
                                         // From an output, the clock pin before it isn't on the way.
                                         const VertexId start = start_of(f, v);
                                         const int k = start == v || !at_start ? 0 : meet(0, start, f.kind == Fanin::Kind::borrow ? f.data_rf : f.from_rf);
                                         fn(f, k, meet(k, v, f.rf));
                                     },
                                     mm, rf);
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
                                 const double from = f.kind == Fanin::Kind::data ? arrival({f.from, f.from_tag, f.mm, f.from_rf, before}) : f.before;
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

            // (setup first, the check's class with by_class, group) -> its endpoints.
            using Lists = std::map<std::tuple<int, int, int>, std::vector<Endpoint>>;

            void read_endpoint(VertexId v, Lists &lists)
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
                                           std::vector<Endpoint> &list = lists[{check.mm == late ? 0 : 1, query_.by_class ? static_cast<int>(check_class(graph_, check)) : 0, check.group}];
                                           if (list.empty() || list.back().vertex != v)
                                               list.emplace_back().vertex = v;
                                           // Of a cell's checks of one kind (one per
                                           // condition), a path meets the tightest.
                                           auto key = [](const Check &c) { return std::tuple(c.launch, c.rf, c.kind, c.clock, c.clock_edge); };
                                           std::vector<Root> &roots = list.back().roots;
                                           const auto same = std::ranges::find_if(roots, [&](const Root &r) { return key(r.check) == key(root); });
                                           if (same == roots.end())
                                           {
                                               roots.push_back({.check = root});
                                               return;
                                           }
                                           if (root.slack() < same->check.slack())
                                               std::swap(same->check, root);
                                           // The looser one can be the tighter with credit.
                                           if (root.clock_vertex != same->check.clock_vertex || root.clock_rf != same->check.clock_rf)
                                               same->others.push_back(root);
                                       });
            }

            // Every way into a state, in a fixed order, and the best one's place.
            std::pair<std::vector<Way>, std::size_t> ways(Root &root, const State &s)
            {
                std::vector<Way> out;
                std::size_t best = 0;
                const double worst = arrival(root, s);
                each_way(s.v,
                         [&](const Fanin &f, int before, int here)
                         {
                             if (f.tag != s.tag || here != s.matched)
                                 return;
                             const double from = f.kind == Fanin::Kind::data ? arrival(root, {f.from, f.from_tag, f.mm, f.from_rf, before}) : credited(root, f);
                             if (!is_set(from))
                                 return;
                             out.push_back({f, before, std::abs(worst - (from + f.delay + ideal(s.v, s.mm, s.rf)))});
                             if (out.back().penalty < out[best].penalty)
                                 best = out.size() - 1;
                         },
                         s.mm, s.rf);
                return {std::move(out), best};
            }

            // An arrival on a path to `root`, with the credit of the worst.
            double arrival(const Root &root, const State &s)
            {
                if (root.credits.empty())
                    return arrival(s);
                const auto it = root.arrived.find({s.v, s.tag, s.rf, s.matched});
                return it == root.arrived.end() ? unset : it->second;
            }
            // What a path that starts by `f` gets back, against the root's first
            // check; and which of the checks is its tightest.
            static std::pair<double, std::size_t> credit(Root &root, const Fanin &f)
            {
                std::pair<double, std::size_t> best{root.credits.empty() ? 0.0 : root.credits[0].of(f), 0};
                for (std::size_t i = 1; i < root.credits.size(); ++i)
                {
                    const double looser = std::abs(root.others[i - 1].required - root.check.required);
                    best = std::min(best, {looser + root.credits[i].of(f), i});
                }
                return best;
            }
            static double credited(Root &root, const Fanin &f) { return f.before + (f.mm == late ? -1 : 1) * credit(root, f).first; }

            // Works out the root's `arrived`: finds every state behind it, then goes
            // forward over them by level. Its check gets the worst path's arrival and credit.
            void give_back(Root &root)
            {
                std::vector<Slacks::Credits> credits;
                credits.emplace_back(slacks_, root.check);
                for (const Check &other : root.others)
                    credits.emplace_back(slacks_, other);
                if (std::ranges::none_of(credits, &Slacks::Credits::any))
                    return;
                root.credits = std::move(credits);
                struct Into
                {
                    State state;
                    std::vector<std::pair<State, double>> data; // a state before it, and the delay from there
                    double starts = unset;
                };
                std::vector<Into> found;
                auto reach = [&](const State &s)
                {
                    if (root.arrived.try_emplace({s.v, s.tag, s.rf, s.matched}, unset).second)
                        found.push_back({s, {}, unset});
                };
                reach({root.check.endpoint, root.check.launch, root.check.mm, root.check.rf, through_});
                for (std::size_t i = 0; i < found.size(); ++i)
                {
                    const State s = found[i].state;
                    each_way(s.v,
                             [&](const Fanin &f, int before, int here)
                             {
                                 if (f.tag != s.tag || here != s.matched)
                                     return;
                                 const double delay = f.delay + ideal(s.v, s.mm, s.rf);
                                 if (f.kind != Fanin::Kind::data)
                                 {
                                     merge(found[i].starts, credited(root, f) + delay, s.mm);
                                     return;
                                 }
                                 const State from{f.from, f.from_tag, f.mm, f.from_rf, before};
                                 if (!is_set(arrival(from)))
                                     return;
                                 reach(from);
                                 found[i].data.emplace_back(from, delay);
                             },
                             s.mm, s.rf);
                }
                std::ranges::stable_sort(found, {}, [&](const Into &x) { return graph_.level(x.state.v); });
                for (const Into &x : found)
                {
                    double worst = x.starts;
                    for (const auto &[from, delay] : x.data)
                        merge(worst, arrival(root, from) + delay, x.state.mm);
                    root.arrived[{x.state.v, x.state.tag, x.state.rf, x.state.matched}] = worst;
                }
                root.check.arrival = arrival(root, {root.check.endpoint, root.check.launch, root.check.mm, root.check.rf, through_});
            }

            // The steps of a candidate, from the endpoint back.
            std::vector<Step> steps(Endpoint &e, const Candidate &c)
            {
                std::vector<const Candidate *> turns;
                for (const Candidate *p = &c; p->parent != graph::none; p = &e.taken[p->parent])
                    turns.push_back(p);
                Root &root = e.roots[c.root];
                State state{e.vertex, root.check.launch, root.check.mm, root.check.rf, through_};
                std::vector<Step> out;
                while (true)
                {
                    auto [all, way] = ways(root, state);
                    if (!turns.empty() && turns.back()->step == out.size())
                    {
                        way = turns.back()->way;
                        turns.pop_back();
                    }
                    const Way next = all[way];
                    out.push_back({state, std::move(all), way});
                    if (next.fanin.kind != Fanin::Kind::data)
                        return out;
                    state = {next.fanin.from, next.fanin.from_tag, state.mm, next.fanin.from_rf, next.matched};
                }
            }

            void search(std::vector<Endpoint> &endpoints, std::vector<TimingPath> &out, std::size_t &gave_up, VertexId &example)
            {
                // The endpoints by their next path's slack; ties in vertex order.
                using Entry = std::pair<double, std::size_t>;
                std::priority_queue<Entry, std::vector<Entry>, std::greater<>> heap;
                for (std::size_t i = 0; i < endpoints.size(); ++i)
                {
                    double worst = std::numeric_limits<double>::infinity();
                    for (const Root &r : endpoints[i].roots)
                        worst = std::min(worst, r.check.slack());
                    heap.push({worst, i});
                }
                const std::size_t first = out.size();
                while (!heap.empty() && out.size() - first < query_.max_paths)
                {
                    const auto [slack, i] = heap.top();
                    if (query_.slack_lesser_than && !(slack < *query_.slack_lesser_than))
                        break;
                    heap.pop();
                    Endpoint &e = endpoints[i];
                    if (!e.credited)
                    {
                        e.credited = true;
                        for (std::uint32_t r = 0; r < e.roots.size(); ++r)
                        {
                            give_back(e.roots[r]);
                            e.push({.slack = e.roots[r].check.slack(), .order = 0, .root = r});
                        }
                        heap.push({e.next.top().slack, i});
                        continue;
                    }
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
                                e.push({.slack = e.roots[c.root].check.slack() + penalty,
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

            PathPoint point(VertexId v, int mm, int rf, EdgeId edge, double arrival, double before, PathUse use) const
            {
                PathPoint out{.vertex = v, .rf = rf, .edge = edge, .arrival = arrival, .incr = arrival - before, .slew = delays_.slew(v, mm, rf)};
                const graph::Vertex &vertex = graph_.vertices()[v];
                if (const Index net = graph_.netlist().pins()[vertex.pin].net; vertex.drives && net != netlist::none)
                {
                    out.capacitance = delays_.load(v, mm, rf);
                    out.fanout = delays_.fanout(net);
                }
                if (edge != graph::none)
                {
                    out.derate = clocks_.derates().factor(edge, mm, rf, use);
                    out.crosstalk = clocks_.derates().crosstalk(delays_, edge, mm, rf, use);
                    const delaycalc::Overrides::Given *given = delays_.overrides() ? delays_.overrides()->delay(edge) : nullptr;
                    out.overridden = given && given->any(mm, rf);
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
                    out.push_back(point(v, mm, s.rf, s.edge, arrival, before, PathUse::clock));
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
                    out.master.push_back(point(s.vertex, mm, s.rf, s.edge, s.arrival, before, PathUse::clock));
                    out.master.back().network_latency = s.network_latency;
                    before = s.arrival;
                }
                return out;
            }

            TimingPath path(Root &from, const std::vector<Step> &back) const
            {
                const State &first = back.back().state;
                const Fanin &start = back.back().ways[back.back().way].fanin;
                const std::size_t tightest = credit(from, start).second;
                const Check &root = tightest == 0 ? from.check : from.others[tightest - 1];
                TimingPath out;
                out.check = root;
                if (!from.credits.empty())
                    out.check.add_credit(from.credits[tightest].of(start));
                const Tag tag = Arrivals::tag(root.launch);
                out.start = start.kind;
                double arrival = 0;
                if (start.kind == Fanin::Kind::launch || start.kind == Fanin::Kind::clock)
                {
                    out.points.push_back(point(start.from, first.mm, start.from_rf, graph::none, start.before, 0, PathUse::clock));
                    arrival = start.before;
                }
                if (start.kind == Fanin::Kind::borrow)
                {
                    out.points.push_back(point(start_of(start, first.v), first.mm, start.data_rf, graph::none, start.before, 0, PathUse::data));
                    arrival = start.before;
                    out.borrowed = start.external;
                }
                if (start.kind == Fanin::Kind::start)
                {
                    out.input_reference = start.reference;
                    out.input_external = start.external;
                }
                else if (!tag.no_latency)
                {
                    const bool borrows = start.kind == Fanin::Kind::borrow;
                    const int mm = borrows ? early : first.mm;
                    out.launch_clock = clock_way(tag.clock, start.point, mm, tag.edge, start.from_rf, borrows ? start.reference : start.before);
                    out.launch_origin = origin(tag.clock, out.launch_clock, mm, tag.edge);
                }
                for (auto s = back.rbegin(); s != back.rend(); ++s)
                {
                    const Fanin &f = s->ways[s->way].fanin;
                    const State &here = s->state;
                    const double from = f.kind == Fanin::Kind::data ? arrival : f.before;
                    const double next = from + f.delay + ideal(here.v, here.mm, here.rf);
                    out.points.push_back(point(here.v, here.mm, here.rf, f.edge, next, arrival, PathUse::data));
                    arrival = next;
                }
                out.check.arrival = arrival;
                if (root.clock_vertex != graph::none && root.clock >= 0 && !root.no_latency)
                {
                    out.capture_clock = clock_way(root.clock, clocks_.network().point(root.clock, root.clock_vertex), 1 - root.mm, root.clock_edge, root.clock_rf,
                                                  root.clock_arrival);
                    out.capture_origin = origin(root.clock, out.capture_clock, 1 - root.mm, root.clock_edge);
                }
                return out;
            }
        };
    }

    CheckClass check_class(const graph::TimingGraph &graph, const Check &check)
    {
        switch (check.kind)
        {
        case CheckKind::setup:
        case CheckKind::hold:
        {
            // A plain gate's has no check of the library's.
            if (check.check == graph::none)
                return CheckClass::clock_gating;
            const netlist::FlatNetlist &n = graph.netlist();
            const netlist::FlatPin &pin = n.pins()[graph.vertices()[check.endpoint].pin];
            const liberty::CompiledCell *cell = pin.is_port() ? nullptr : n.instances()[pin.instance].shape;
            return cell && cell->is_clock_gate ? CheckClass::clock_gating : CheckClass::data;
        }
        case CheckKind::recovery:
        case CheckKind::removal:
            return CheckClass::async;
        case CheckKind::data_setup:
        case CheckKind::data_hold:
            return CheckClass::data_to_data;
        case CheckKind::nochange_setup:
        case CheckKind::nochange_hold:
            return CheckClass::nochange;
        case CheckKind::output:
            break;
        }
        return CheckClass::data;
    }

    PulseWays pulse_ways(const Slacks &slacks, const PulseCheck &check)
    {
        const PathQuery none;
        return PathFinder(slacks, none, nullptr).pulse(check);
    }

    bool takes(const PathQuery &q, const graph::TimingGraph &graph, const PulseCheck &c)
    {
        if (q.from || !q.through.empty() || (q.slack_lesser_than && !(c.slack() < *q.slack_lesser_than)) || (q.slack_greater_than && !(c.slack() > *q.slack_greater_than)) ||
            (!q.groups.empty() && std::ranges::find(q.groups, c.clock) == q.groups.end()))
            return false;
        const auto reaches = [&](int edge, int rf) { return q.to->has(graph.vertex(c.pin, false), rf) || q.to->has(graph.vertex(c.pin, true), rf) || q.to->has_clock(c.clock, edge); };
        // A period is between edges of either kind.
        return !q.to || reaches(c.end.edge, c.end.rf) || (c.kind == PulseKind::period && reaches(1 - c.end.edge, 1 - c.end.rf));
    }

    std::vector<TimingPath> find_paths(const Slacks &slacks, const PathQuery &query, util::Executor *executor, util::MessageLog *messages)
    {
        return PathFinder(slacks, query, executor).run(messages);
    }
}
