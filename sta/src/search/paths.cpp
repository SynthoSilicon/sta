#include "search/paths.hpp"

#include "search/path_recalc.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <tuple>
#include <utility>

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
                  through_(static_cast<int>(query.through.size())), filtered_(query.from || through_ > 0), sigmas_(clocks_.sigmas()),
                  waits_(sigmas_ != 0 || query.recalc == Recalc::worst), executor_(executor)
            {
                if (query.recalc != Recalc::off)
                    recalc_.emplace(slacks, query.crosstalk);
                if (filtered_)
                    filter(executor);
            }

            std::vector<TimingPath> run(util::MessageLog *messages)
            {
                std::vector<TimingPath> out;
                if (query_.max_paths == 0 || query_.nworst == 0)
                    return out;
                Lists lists = read_ends(executor_);
                std::size_t gave_up = 0;
                VertexId example = graph::none;
                for (auto &[key, endpoints] : lists)
                    search(endpoints, out, gave_up, example);
                if (unsure_ && messages)
                    messages->report("STA-SRC-034", util::Severity::warning,
                                     std::format("path_recalc worst timed {} paths again at each of {} endpoint(s) and stopped there: the worst listed may not be the worst. Slack of the "
                                                 "others may be as low as {:.4g} ns at {}; raise path_recalc_limit to look at more",
                                                 query_.recalc_limit, unsure_, 1e9 * unsure_slack_, graph_.netlist().pin_name(graph_.vertices()[unsure_at_].pin)));
                if (gave_up && messages)
                    messages->report("STA-SRC-026", util::Severity::warning,
                                     std::format("paths are missing: the search gave up on {} endpoint(s) (first {}) after {} paths there that the "
                                                 "query leaves out (-distinct_routes, -slack_above) or, with statistical timing, that others may be worse than; narrow it with -from, -through or -to",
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
            // The worst arrivals behind a root, by place(): numbered as they are added.
            class Arrived
            {
            public:
                static constexpr std::uint32_t none = 0xffffffff;

                bool empty() const { return values_.empty(); }
                void clear()
                {
                    slots_.clear();
                    values_.clear();
                }
                /// @brief An arrival's number, and whether it is new.
                std::pair<std::uint32_t, bool> add(std::uint64_t key)
                {
                    if (2 * (values_.size() + 1) > slots_.size())
                        grow();
                    Slot &slot = slots_[look(key)];
                    if (slot.at != none)
                        return {slot.at, false};
                    slot = {key, static_cast<std::uint32_t>(values_.size())};
                    values_.push_back(unset);
                    return {slot.at, true};
                }
                double &operator[](std::uint32_t number) { return values_[number]; }
                double operator[](std::uint32_t number) const { return values_[number]; }
                /// @brief Not set for one that was never added.
                double find(std::uint64_t key) const
                {
                    if (slots_.empty())
                        return unset;
                    const Slot &slot = slots_[look(key)];
                    return slot.at == none ? unset : values_[slot.at];
                }

            private:
                struct Slot
                {
                    std::uint64_t key = 0;
                    std::uint32_t at = none;
                };
                // Where a key is, or would be. At most half of the slots, a power of 2, are taken.
                std::size_t look(std::uint64_t key) const
                {
                    const std::uint64_t h = key * 0x9E3779B97F4A7C15ull;
                    std::size_t i = (h ^ h >> 32) & (slots_.size() - 1);
                    while (slots_[i].at != none && slots_[i].key != key)
                        i = (i + 1) & (slots_.size() - 1);
                    return i;
                }
                void grow()
                {
                    const std::vector<Slot> old = std::exchange(slots_, std::vector<Slot>(std::max<std::size_t>(64, 2 * slots_.size())));
                    for (const Slot &slot : old)
                        if (slot.at != none)
                            slots_[look(slot.key)] = slot;
                }
                std::vector<Slot> slots_;
                std::vector<double> values_;
            };
            // The states behind a root, those of a lower level first, and the ways into
            // them: data from other states, and starts.
            struct Behind
            {
                struct Into
                {
                    State state;
                    std::uint32_t at; // in Root::arrived
                    std::size_t data, data_end, starts, starts_end;
                };
                struct Data
                {
                    std::uint32_t from; // in Root::arrived
                    double delay;
                    Spread spread;
                };
                std::vector<Into> states;
                std::vector<Data> data;
                std::vector<Fanin> starts;
            };
            // With statistical timing: what a spread costs in the search, as something that adds up.
            struct Price
            {
                double variance = 0, third = 0;
                // For the lines not going through 0.
                double offset = 0;

                double of(const Spread &s) const { return variance * s.variance + third * s.third; }
                bool none() const { return *this == Price{}; }
                bool operator==(const Price &) const = default;
            };
            struct Root
            {
                Check check;
                // Checks of one kind at another clock pin: a path has its tightest.
                std::vector<Check> others;
                // What each start gets back, by check; empty for none.
                std::vector<Slacks::Credits> credits;
                // The worst arrivals behind the root, less what their paths get back
                // and with the price of their spread. Empty: they are Arrivals'.
                Arrived arrived;
                Price price;
            };
            // A path found, waiting for those that may be worse.
            struct Ready
            {
                Candidate candidate;
                TimingPath path;
                std::vector<VertexId> pins;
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
                std::map<std::pair<double, std::size_t>, Ready> ready; // by slack
                std::size_t order = 0;
                std::size_t found = 0;
                std::size_t skipped = 0;
                std::size_t timed = 0; // again, by Recalc::worst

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
                    ready = {};
                }
                bool empty() const { return next.empty() && ready.empty(); }
                // What the next path's slack is at the least.
                double bound() const
                {
                    double out = next.empty() ? std::numeric_limits<double>::infinity() : next.top().slack;
                    return ready.empty() ? out : std::min(out, ready.begin()->first.first);
                }
            };

            // Endpoints whose credit is worked out at once: each keeps its arrivals until its
            // paths are found.
            static constexpr std::size_t most_at_once = 32;

            const Slacks &slacks_;
            const PathQuery &query_;
            const Arrivals &data_;
            const ClockArrivals &clocks_;
            const delaycalc::DelayCalc &delays_;
            const graph::TimingGraph &graph_;
            const int through_;
            const bool filtered_;
            const double sigmas_; // 0: timing isn't statistical
            const bool waits_;    // paths come in another order than their slacks
            util::Executor *const executor_;
            std::optional<PathRecalc> recalc_;
            // Endpoints where Recalc::worst came to its limit, and the lowest slack a path it
            // didn't look at may have.
            std::size_t unsure_ = 0;
            double unsure_slack_ = std::numeric_limits<double>::infinity();
            VertexId unsure_at_ = graph::none;
            // The worst arrival over the paths that match -from and have met
            // `matched` of the -through sets: [arrival][matched].
            struct Value
            {
                double v[2][2] = {{unset, unset}, {unset, unset}};
            };
            std::vector<Value> values_;
            // Beside them, the worst() spreads (statistical timing).
            std::vector<Spreads> spreads_;

            bool wanted(int mm) const { return query_.unconstrained ? mm == late : mm == late ? query_.setup : query_.hold; }

            // The sets met once the path is past `v`. Greedy, so that every path
            // has one count at each of its pins.
            int meet(int matched, VertexId v, int rf) const
            {
                while (matched < through_ && query_.through[static_cast<std::size_t>(matched)].has(v, rf))
                    ++matched;
                return matched;
            }

            std::size_t place(VertexId v, const Arrival *a, int matched) const
            {
                return (data_.first(v) + static_cast<std::size_t>(a - data_.at(v).data())) * static_cast<std::size_t>(through_ + 1) + static_cast<std::size_t>(matched);
            }
            Value &value(VertexId v, const Arrival *a, int matched) { return values_[place(v, a, matched)]; }
            double arrival(const State &s) { return arrival(s, data_.find(s.v, s.tag)); }
            // `a`: the state's in Arrivals, if there is one.
            double arrival(const State &s, const Arrival *a)
            {
                if (!a || !is_set(a->v[s.mm][s.rf]))
                    return unset;
                return filtered_ ? value(s.v, a, s.matched).v[s.mm][s.rf] : a->v[s.mm][s.rf];
            }

            // The worst() spread of those paths.
            Spread spread(const State &s) const
            {
                const Arrival *a = sigmas_ == 0 ? nullptr : data_.find(s.v, s.tag);
                return !a ? Spread{} : filtered_ ? spreads_[place(s.v, a, s.matched)][s.mm][s.rf] : data_.spread(*a, s.mm, s.rf);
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
                if (sigmas_ != 0)
                    spreads_.resize(values_.size());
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
                                 const State state{f.from, f.from_tag, f.mm, f.from_rf, before};
                                 const double from = f.kind == Fanin::Kind::data ? arrival(state) : f.before;
                                 double &at = value(v, a, here).v[f.mm][f.rf];
                                 if (sigmas_ != 0 && is_set(from))
                                 {
                                     const Spread way = (f.kind == Fanin::Kind::data ? spread(state) : f.before_spread) + f.spread;
                                     Spread &most = spreads_[place(v, a, here)][f.mm][f.rf];
                                     most = is_set(at) ? worst(most, way) : way;
                                 }
                                 merge(at, from + f.delay + ideal(v, f.mm, f.rf), f.mm);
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

            // A pin that data gets to and goes no further, for the data that isn't checked there:
            // all of it without a capturing clock, else what no clock launches. (Clock groups
            // and false paths leave out the rest on purpose.)
            void read_end(VertexId v, Lists &lists)
            {
                if (data_.at(v).empty() || !graph_.vertices()[v].loads || data_.defines_clock(v))
                    return;
                bool ends = true;
                const ModeArcs &arcs = *clocks_.network().arcs_ptr();
                graph_.for_each_out(v,
                                    [&](EdgeId e)
                                    {
                                        const ClockEdge kind = clocks_.network().edge_kind(e);
                                        ends &= arcs.disabled(e) || (kind != ClockEdge::combinational && kind != ClockEdge::preset_clear);
                                    });
                if (!ends)
                    return;
                std::vector<TagId> checked;
                slacks_.for_each_check(v, [&](const Check &c) { checked.push_back(c.launch); });
                const bool captured = slacks_.captures(v);
                // (The same paths may have a tag without the clock's latency too.)
                for (const Arrival &a : data_.at(v))
                {
                    const Tag tag = Arrivals::tag(a.tag);
                    if (tag.no_latency || (captured && tag.clock >= 0) || std::ranges::find(checked, a.tag) != checked.end())
                        continue;
                    for (const int rf : {rise, fall})
                        if (is_set(a.v[late][rf]))
                            read_root(v, {.kind = CheckKind::unconstrained, .mm = late, .endpoint = v, .launch = a.tag, .rf = rf, .group = slacks_.default_group(), .sigmas = sigmas_}, lists);
                }
            }

            // Every endpoint's checks that the query wants. Each part of the design makes its
            // own lists, which are put together in order: the same for any thread count.
            Lists read_ends(util::Executor *executor)
            {
                const std::vector<EndpointSlack> &ends = slacks_.endpoints();
                const std::size_t n = query_.unconstrained ? graph_.vertices().size() : ends.size();
                constexpr std::size_t grain = 1024;
                std::vector<Lists> parts(util::Executor::chunk_count(n, grain));
                const auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t i = begin; i < end; ++i)
                        if (Lists &part = parts[i / grain]; query_.unconstrained)
                            read_end(static_cast<VertexId>(i), part);
                        else if (i == 0 || ends[i].endpoint != ends[i - 1].endpoint) // it has one for each group
                            read_endpoint(ends[i].endpoint, part);
                };
                if (executor)
                    executor->parallel_for(n, grain, body);
                else
                    body(0, n);
                std::map<Lists::key_type, std::size_t> sizes;
                for (const Lists &part : parts)
                    for (const auto &[key, endpoints] : part)
                        sizes[key] += endpoints.size();
                Lists out;
                for (const auto &[key, size] : sizes)
                    out[key].reserve(size);
                for (Lists &part : parts)
                {
                    for (auto &[key, endpoints] : part)
                        std::ranges::move(endpoints, std::back_inserter(out[key]));
                    part.clear();
                }
                return out;
            }

            void read_endpoint(VertexId v, Lists &lists)
            {
                slacks_.for_each_check(v, [&](const Check &check) { read_root(v, check, lists); });
            }

            void read_root(VertexId v, const Check &check, Lists &lists)
            {
                if (!wanted(check.mm) || (!query_.groups.empty() && std::ranges::find(query_.groups, check.group) == query_.groups.end()))
                    return;
                if (query_.to && !query_.to->has(v, check.rf) && !query_.to->has_clock(check.clock, check.clock_edge))
                    return;
                Check root = check;
                const State state{v, check.launch, check.mm, check.rf, through_};
                root.arrival = arrival(state);
                root.arrival_spread = spread(state);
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
                // The looser one can be the tighter with credit, for a path that varies less, or
                // for one that switches faster.
                if (recalc_ || root.clock_vertex != same->check.clock_vertex || root.clock_rf != same->check.clock_rf ||
                    root.clock_spread != same->check.clock_spread || root.value_spread != same->check.value_spread)
                    same->others.push_back(root);
            }

            // What a spread adds to an arrival of the search.
            static double cost(const Root &root, const Spread &spread, int mm) { return mm == late ? root.price.of(spread) : -root.price.of(spread); }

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
                             out.push_back({f, before, std::abs(worst - (from + f.delay + ideal(s.v, s.mm, s.rf) + cost(root, f.spread, f.mm)))});
                             if (out.back().penalty < out[best].penalty)
                                 best = out.size() - 1;
                         },
                         s.mm, s.rf);
                return {std::move(out), best};
            }

            // A state's in Root::arrived (a root is of one `mm`); `a`: its arrival.
            std::uint64_t key(const State &s, const Arrival *a) const { return 2 * static_cast<std::uint64_t>(place(s.v, a, s.matched)) + static_cast<std::uint64_t>(s.rf); }

            // An arrival on a path to `root`, with the credit of the worst.
            double arrival(const Root &root, const State &s)
            {
                if (root.arrived.empty())
                    return arrival(s);
                const Arrival *a = data_.find(s.v, s.tag);
                return a ? root.arrived.find(key(s, a)) : unset;
            }
            static const Check &check(const Root &root, std::size_t i) { return i == 0 ? root.check : root.others[i - 1]; }
            // What a path that starts by `f` gets back, against the root's first
            // check; and which of the checks is its tightest.
            static std::pair<double, std::size_t> credit(Root &root, const Fanin &f)
            {
                std::pair<double, std::size_t> best{std::numeric_limits<double>::infinity(), 0};
                const auto required = [&](std::size_t i)
                {
                    const Check &c = check(root, i);
                    return (c.mm == late ? c.required : -c.required) - root.price.of(c.clock_spread + c.value_spread);
                };
                for (std::size_t i = 0; i < root.credits.size(); ++i)
                {
                    const Slacks::Credit c = root.credits[i].of(f);
                    best = std::min(best, {(i == 0 ? 0 : required(i) - required(0)) + c.time + root.price.of(c.spread), i});
                }
                return root.credits.empty() ? std::pair<double, std::size_t>{0.0, 0} : best;
            }
            static double credited(Root &root, const Fanin &f) { return f.before + cost(root, f.before_spread, f.mm) + (f.mm == late ? -1 : 1) * credit(root, f).first; }

            // The slack of a root's best path, as the search counts it: a bound of the
            // slack of each of its paths once their penalties are added.
            double best(Root &root)
            {
                if (root.price.none())
                    return root.check.mean_slack();
                const Check &c = root.check;
                const double at = arrival(root, {c.endpoint, c.launch, c.mm, c.rf, through_});
                return (c.mm == late ? c.required - at : at - c.required) - root.price.of(c.clock_spread + c.value_spread) - root.price.offset;
            }

            // For an endpoint's roots, whose best paths are its first candidates. Changes
            // nothing but the endpoint: several can be done at once.
            void give_back(Endpoint &e)
            {
                e.credited = true;
                for (std::uint32_t r = 0; r < e.roots.size(); ++r)
                {
                    give_back(e.roots[r]);
                    e.push({.slack = best(e.roots[r]), .order = 0, .root = r});
                }
            }

            // Works out the root's `arrived`: finds every state behind it, then goes
            // forward over them by level. Its check gets the worst path's arrival and credit.
            void give_back(Root &root)
            {
                std::vector<Slacks::Credits> credits;
                credits.emplace_back(slacks_, root.check);
                for (const Check &other : root.others)
                    credits.emplace_back(slacks_, other);
                // (A variance no path has costs nothing.)
                double most = root.check.variance();
                for (const Check &other : root.others)
                    most = std::max(most, other.variance());
                if (std::ranges::none_of(credits, &Slacks::Credits::any) && most == 0)
                    return;
                root.credits = std::move(credits);
                const Behind found = behind(root);
                if (most == 0)
                {
                    settle(root, found);
                    root.check.arrival = arrival(root, {root.check.endpoint, root.check.launch, root.check.mm, root.check.rf, through_});
                    root.check.arrival_spread = {};
                    return;
                }
                // Towards the variance of the worst path. Any is right, and the
                // closer, the fewer paths are looked at. Between a price whose
                // worst path has more variance and one whose has less, neither path need
                // be the worst: the price with the highest bound is taken.
                const auto [low, high] = ratios(root, found);
                const auto price = [&](const Price &p)
                {
                    root.price = p;
                    settle(root, found);
                };
                const double least = 1e-4 * most;
                double at = most, less = least, more = most, highest = -std::numeric_limits<double>::infinity();
                // The third moment for each unit of variance, of the worst path.
                double ratio = high;
                Price chosen;
                bool turned = false;
                for (int i = 0; i < 4 || (turned && i < 12); ++i)
                {
                    price(price_at(at, ratio, low, high, most));
                    if (const double bound = best(root); bound > highest)
                    {
                        highest = bound;
                        chosen = root.price;
                    }
                    const Spread spread = path(root, steps(root, {})).check.spread();
                    const double now = std::max(spread.variance, least);
                    ratio = std::clamp(spread.third / now, low, high);
                    if (std::abs(now - at) <= 1e-3 * at || more - less <= 1e-3 * more)
                        break;
                    turned = turned || (i > 0 && now > at);
                    (now > at ? less : more) = at;
                    at = now > less && now < more ? now : std::sqrt(less * more);
                }
                if (chosen != root.price)
                    price(chosen);
            }

            // The least and the most third moment for each unit of variance among the parts of
            // the paths to a root: a path's own is between them.
            static std::pair<double, double> ratios(Root &root, const Behind &found)
            {
                double low = std::numeric_limits<double>::infinity(), high = -low;
                const auto add = [&](const Spread &s)
                {
                    if (!(s.variance > 0))
                        return;
                    // (What is left of a sum by rounding has no skewness to speak of.)
                    const double most = std::sqrt(s.variance), ratio = std::clamp(s.third / s.variance, -most, most);
                    low = std::min(low, ratio);
                    high = std::max(high, ratio);
                };
                for (const Behind::Data &d : found.data)
                    add(d.spread);
                for (const Fanin &f : found.starts)
                {
                    add(f.spread);
                    for (std::size_t i = 0; i <= root.others.size(); ++i)
                    {
                        const Check &c = check(root, i);
                        add(f.before_spread + c.clock_spread + c.value_spread - root.credits[i].of(f).spread);
                    }
                }
                return low <= high ? std::pair{low, high} : std::pair{0.0, 0.0};
            }

            // Lines that margin() is never above, for spreads with a variance V up to `most` and a third
            // moment of R * V, R from `low` to `high`; near it at the variance V0 and `ratio`.
            // With n standard deviations and w = skew_weight(n) margin() is
            //   n sqrt(V) + w K / V = n sqrt(V) + w K / V0 + w R (1 - V / V0),
            // where the last R is at the most `high` below V0, and `low` counts above it. What is
            // left of either once a line in V is taken off has one maximum.
            Price price_at(double variance, double ratio, double low, double high, double most) const
            {
                const double weight = skew_weight(sigmas_), root = std::sqrt(variance);
                if (weight == 0 || (low == 0 && high == 0))
                    return {.variance = sigmas_ / (2 * root), .offset = sigmas_ * root / 2};
                Price out{.variance = sigmas_ / (2 * root) - weight * ratio / variance, .third = weight / variance};
                const auto left = [&](double r, double from, double to)
                {
                    const double slope = out.variance + weight * r / variance; // of n sqrt(V) - slope V + w r
                    const double at = slope > 0 ? std::clamp(sigmas_ * sigmas_ / (4 * slope * slope), from, to) : to;
                    return sigmas_ * std::sqrt(at) - slope * at + weight * r;
                };
                out.offset = std::max(left(high, 0, variance), left(low, variance, std::max(variance, most)));
                return out;
            }

            Behind behind(Root &root)
            {
                Behind found;
                root.arrived.clear();
                // The number of a state, which has the arrival `a`.
                const auto reach = [&](const State &s, const Arrival *a)
                {
                    const auto [at, added] = root.arrived.add(key(s, a));
                    if (added)
                        found.states.push_back({s, at, 0, 0, 0, 0});
                    return at;
                };
                const Check &c = root.check;
                reach({c.endpoint, c.launch, c.mm, c.rf, through_}, data_.find(c.endpoint, c.launch));
                for (std::size_t i = 0; i < found.states.size(); ++i)
                {
                    const State s = found.states[i].state;
                    const std::size_t data = found.data.size(), starts = found.starts.size();
                    each_way(s.v,
                             [&](const Fanin &f, int before, int here)
                             {
                                 if (f.tag != s.tag || here != s.matched)
                                     return;
                                 if (f.kind != Fanin::Kind::data)
                                 {
                                     found.starts.push_back(f);
                                     return;
                                 }
                                 const State from{f.from, f.from_tag, f.mm, f.from_rf, before};
                                 const Arrival *a = data_.find(from.v, from.tag);
                                 if (is_set(arrival(from, a)))
                                     found.data.push_back({reach(from, a), f.delay, f.spread});
                             },
                             s.mm, s.rf);
                    Behind::Into &x = found.states[i];
                    x.data = data, x.data_end = found.data.size();
                    x.starts = starts, x.starts_end = found.starts.size();
                }
                std::ranges::stable_sort(found.states, {}, [&](const Behind::Into &x) { return graph_.level(x.state.v); });
                return found;
            }

            void settle(Root &root, const Behind &found)
            {
                for (const Behind::Into &x : found.states)
                {
                    const State &s = x.state;
                    const double latency = ideal(s.v, s.mm, s.rf);
                    double worst = unset;
                    for (std::size_t i = x.starts; i < x.starts_end; ++i)
                    {
                        const Fanin &f = found.starts[i];
                        merge(worst, credited(root, f) + (f.delay + latency) + cost(root, f.spread, s.mm), s.mm);
                    }
                    for (std::size_t i = x.data; i < x.data_end; ++i)
                    {
                        const auto &[from, delay, spread] = found.data[i];
                        merge(worst, root.arrived[from] + (delay + latency) + cost(root, spread, s.mm), s.mm);
                    }
                    root.arrived[x.at] = worst;
                }
            }

            // The steps of a candidate, from the endpoint back.
            std::vector<Step> steps(Endpoint &e, const Candidate &c)
            {
                std::vector<const Candidate *> turns;
                for (const Candidate *p = &c; p->parent != graph::none; p = &e.taken[p->parent])
                    turns.push_back(p);
                return steps(e.roots[c.root], std::move(turns));
            }
            // Those of a root's best path but for its turns, the last one first.
            std::vector<Step> steps(Root &root, std::vector<const Candidate *> turns)
            {
                State state{root.check.endpoint, root.check.launch, root.check.mm, root.check.rf, through_};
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
                        // With those right after it, which most likely come up too: as many as
                        // there are paths to find. The same ones for any number of threads.
                        std::vector<std::size_t> batch{i};
                        const std::size_t most = std::min(most_at_once, query_.max_paths - (out.size() - first));
                        while (batch.size() < most && !heap.empty() && !endpoints[heap.top().second].credited &&
                               !(query_.slack_lesser_than && !(heap.top().first < *query_.slack_lesser_than)))
                        {
                            batch.push_back(heap.top().second);
                            heap.pop();
                        }
                        const auto body = [&](std::size_t begin, std::size_t end)
                        {
                            for (std::size_t k = begin; k < end; ++k)
                                give_back(endpoints[batch[k]]);
                        };
                        if (executor_ && batch.size() > 1)
                            executor_->parallel_for(batch.size(), 1, body);
                        else
                            body(0, batch.size());
                        for (const std::size_t k : batch)
                            heap.push({endpoints[k].bound(), k});
                        continue;
                    }
                    // A path nothing to come can be worse than.
                    if (!e.ready.empty() && (e.next.empty() || e.ready.begin()->first.first <= e.next.top().slack))
                    {
                        Ready found = std::move(e.ready.begin()->second);
                        e.ready.erase(e.ready.begin());
                        if (accept(e, found.path.slack(), std::move(found.pins)))
                        {
                            if (query_.recalc == Recalc::listed)
                                found.path = path(e.roots[found.candidate.root], steps(e, found.candidate), true);
                            out.push_back(std::move(found.path));
                            if (++e.found == query_.nworst)
                            {
                                e.done();
                                continue;
                            }
                        }
                        else
                            ++e.skipped;
                        go_on(e, i, heap, gave_up, example);
                        continue;
                    }
                    if (query_.recalc == Recalc::worst && e.timed >= query_.recalc_limit)
                    {
                        ++unsure_;
                        if (e.next.top().slack < unsure_slack_)
                        {
                            unsure_slack_ = e.next.top().slack;
                            unsure_at_ = e.vertex;
                        }
                        // Those it has are still paths, and most likely the worst.
                        e.next = {};
                        go_on(e, i, heap, gave_up, example);
                        continue;
                    }
                    const Candidate c = e.next.top();
                    e.next.pop();
                    const std::vector<Step> back = steps(e, c);
                    if (waits_)
                    {
                        TimingPath found = path(e.roots[c.root], back, query_.recalc == Recalc::worst);
                        ++e.timed;
                        const std::pair key{found.slack(), e.order++};
                        e.ready.emplace(key, Ready{c, std::move(found), pins(back)});
                    }
                    else if (accept(e, c.slack, pins(back)))
                    {
                        out.push_back(path(e.roots[c.root], back, recalc_.has_value()));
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
                                e.push({.slack = best(e.roots[c.root]) + penalty,
                                        .order = 0,
                                        .root = c.root,
                                        .parent = taken,
                                        .step = static_cast<std::uint32_t>(s),
                                        .way = static_cast<std::uint32_t>(w),
                                        .penalty = penalty});
                            }
                    go_on(e, i, heap, gave_up, example);
                }
                if (query_.recalc == Recalc::listed && query_.slack_lesser_than)
                    out.erase(std::remove_if(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), [&](const TimingPath &p) { return !(p.slack() < *query_.slack_lesser_than); }), out.end());
                // Adding a path up can round differently from its place in the search.
                std::stable_sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(),
                                 [](const TimingPath &a, const TimingPath &b) { return a.slack() < b.slack(); });
            }

            // Whether so many paths wait that the search isn't getting anywhere.
            bool too_many(std::size_t ready, std::size_t wanted) const { return query_.recalc != Recalc::worst && ready >= query_.skip_limit && ready - query_.skip_limit >= wanted; }

            // Puts an endpoint back in the queue for its next path, unless there is none.
            template <typename Heap>
            void go_on(Endpoint &e, std::size_t i, Heap &heap, std::size_t &gave_up, VertexId &example) const
            {
                if (e.empty() || (query_.slack_lesser_than && !(e.bound() < *query_.slack_lesser_than)))
                    e.done();
                else if (!e.next.empty() && (e.skipped >= query_.skip_limit || too_many(e.ready.size(), query_.nworst - e.found)))
                {
                    if (gave_up++ == 0)
                        example = e.vertex;
                    // Those found so far are still paths, and most likely the worst.
                    e.next = {};
                    if (e.ready.empty())
                        e.done();
                    else
                        heap.push({e.bound(), i});
                }
                else
                    heap.push({e.bound(), i});
            }

            // The pins a path goes over, for unique_pins.
            std::vector<VertexId> pins(const std::vector<Step> &back) const
            {
                std::vector<VertexId> out;
                if (!query_.unique_pins)
                    return out;
                for (const Step &s : back)
                    out.push_back(s.state.v);
                const VertexId start = start_of(back.back().ways[back.back().way].fanin, back.back().state.v);
                if (start != out.back())
                    out.push_back(start);
                return out;
            }

            bool accept(Endpoint &e, double slack, std::vector<VertexId> pins) const
            {
                if (query_.slack_greater_than && !(slack > *query_.slack_greater_than))
                    return false;
                return !query_.unique_pins || e.pins.insert(std::move(pins)).second;
            }

            PathPoint point(VertexId v, int mm, int rf, EdgeId edge, double arrival, double before, PathUse use, const Spread &spread, const Spread &spread_before) const
            {
                PathPoint out{.vertex = v, .rf = rf, .edge = edge, .arrival = arrival, .incr = arrival - before, .spread = spread, .incr_spread = {std::max(0.0, spread.variance - spread_before.variance), spread.third - spread_before.third},
                              .slew = delays_.slew(v, mm, rf), .mm = mm};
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
                Spread spread_before;
                bool ideal = false; // from the last point on
                for (const ClockArrivals::Step &s : clocks_.way(clock, at, mm, edge, rf))
                {
                    const double arrival = s.point == at ? last : clocks_.raw(clock, s.point, mm, edge, s.rf);
                    const ClockPoint &here = clocks_.network().points(clock)[static_cast<std::size_t>(s.point)];
                    const Spread spread = clocks_.spread(clock, s.point, mm, edge, s.rf);
                    out.push_back(point(here.vertex, mm, s.rf, s.edge, arrival, before, PathUse::clock, spread, spread_before));
                    out.back().ideal = ideal;
                    ideal = !here.propagated;
                    before = arrival;
                    spread_before = spread;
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
                Spread spread_before;
                for (const ClockArrivals::SourceStep &s : master.steps)
                {
                    out.master.push_back(point(s.vertex, mm, s.rf, s.edge, s.arrival, before, PathUse::clock, s.spread, spread_before));
                    out.master.back().network_latency = s.network_latency;
                    out.master.back().ideal = s.ideal;
                    before = s.arrival;
                    spread_before = s.spread;
                }
                return out;
            }

            // The tightest of a root's checks for one path; `end`: timed again up to there.
            Check tightest(Root &from, const Fanin &start, double arrival, const Spread &spread, const PathPoint *end = nullptr) const
            {
                std::optional<Check> out;
                for (std::size_t i = 0; i <= (from.credits.empty() && !recalc_ ? 0 : from.others.size()); ++i)
                {
                    Check c = check(from, i);
                    c.arrival = arrival;
                    c.arrival_spread = spread;
                    if (!from.credits.empty())
                    {
                        const Slacks::Credit credit = from.credits[i].of(start);
                        c.add_credit(credit.time, credit.spread);
                    }
                    if (end)
                        recalc_->check(c, *end);
                    if (!out || c.slack() < out->slack())
                        out = c;
                }
                return *out;
            }

            TimingPath path(Root &from, const std::vector<Step> &back, bool again = false)
            {
                const State &first = back.back().state;
                const Fanin &start = back.back().ways[back.back().way].fanin;
                TimingPath out;
                const Check &root = from.check; // (the others are of the same launch and clock)
                const Tag tag = Arrivals::tag(root.launch);
                out.start = start.kind;
                double arrival = 0;
                Spread spread;
                if (start.kind == Fanin::Kind::launch || start.kind == Fanin::Kind::clock)
                {
                    out.points.push_back(point(start.from, first.mm, start.from_rf, graph::none, start.before, 0, PathUse::clock, start.before_spread, {}));
                    arrival = start.before;
                    spread = start.before_spread;
                }
                if (start.kind == Fanin::Kind::borrow)
                {
                    out.points.push_back(point(start_of(start, first.v), first.mm, start.data_rf, graph::none, start.before, 0, PathUse::data, {}, {}));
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
                    const Spread varied = (f.kind == Fanin::Kind::data ? spread : f.before_spread) + f.spread;
                    out.points.push_back(point(here.v, here.mm, here.rf, f.edge, next, arrival, PathUse::data, varied, spread));
                    arrival = next;
                    spread = varied;
                }
                out.check = tightest(from, start, arrival, spread);
                if (again)
                {
                    out.slack_before = out.check.slack();
                    recalc_->time(out.points, first.mm, root.launch);
                    const PathPoint &end = out.points.back();
                    out.check = tightest(from, start, end.arrival, sigmas_ == 0 ? Spread{} : end.spread, &end);
                }
                if (const Check &c = out.check; c.clock_vertex != graph::none && c.clock >= 0 && !c.no_latency)
                {
                    out.capture_clock = clock_way(c.clock, clocks_.network().point(c.clock, c.clock_vertex), 1 - c.mm, c.clock_edge, c.clock_rf, c.clock_arrival);
                    out.capture_origin = origin(c.clock, out.capture_clock, 1 - c.mm, c.clock_edge);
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
            const le::liberty::CompiledCell *cell = pin.is_port() ? nullptr : n.instances()[pin.instance].shape;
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
        case CheckKind::unconstrained:
            break;
        }
        return CheckClass::data;
    }

    PulseWays pulse_ways(const Slacks &slacks, const PulseCheck &check)
    {
        const PathQuery none;
        return PathFinder(slacks, none, nullptr).pulse(check);
    }

    std::vector<ClassSlack> class_slacks(const Slacks &slacks, util::Executor *executor, util::MessageLog *messages, bool failing)
    {
        const graph::TimingGraph &graph = slacks.arrivals().graph();
        const std::vector<EndpointSlack> &all = slacks.endpoints();
        // The classes behind each of those, as bits.
        std::vector<std::uint8_t> classes(all.size(), 0);
        auto read = [&](std::size_t begin, std::size_t end)
        {
            for (std::size_t i = begin; i < end; ++i)
            {
                const VertexId v = all[i].endpoint;
                if (i > 0 && all[i - 1].endpoint == v)
                    continue; // read with the first of its endpoint
                if (failing)
                {
                    bool any = false;
                    for (std::size_t k = i; k < all.size() && all[k].endpoint == v; ++k)
                        any = any || all[k].slack < 0;
                    if (!any)
                        continue;
                }
                slacks.for_each_check(v,
                                      [&](const Check &check)
                                      {
                                          for (std::size_t k = i; k < all.size() && all[k].endpoint == v; ++k)
                                              if (all[k].mm == check.mm && all[k].group == check.group)
                                                  classes[k] |= static_cast<std::uint8_t>(1u << static_cast<int>(check_class(graph, check)));
                                      });
            }
        };
        if (executor)
            executor->parallel_for(all.size(), 256, read);
        else
            read(0, all.size());

        std::vector<ClassSlack> out;
        if (!failing)
            out.reserve(all.size());
        PathQuery mixed{.setup = slacks.inputs().setup, .hold = slacks.inputs().hold, .by_class = true, .max_paths = std::numeric_limits<std::size_t>::max()};
        if (failing)
            mixed.slack_lesser_than = 0.0;
        for (std::size_t i = 0; i < all.size();)
        {
            const VertexId v = all[i].endpoint;
            const std::size_t first = i;
            bool several = false;
            for (; i < all.size() && all[i].endpoint == v; ++i)
                several = several || std::popcount(classes[i]) > 1;
            if (several)
            {
                if (!mixed.to)
                    mixed.to.emplace().vertices.resize(graph.vertices().size(), 0);
                mixed.to->vertices[v] = 3;
                continue;
            }
            for (std::size_t k = first; k < i; ++k)
                if (classes[k] && (!failing || all[k].slack < 0))
                    out.push_back({v, all[k].mm, static_cast<CheckClass>(std::countr_zero(classes[k])), all[k].slack});
        }
        if (mixed.to)
            for (const TimingPath &p : find_paths(slacks, mixed, executor, messages))
                out.push_back({p.check.endpoint, p.check.mm, check_class(graph, p.check), p.slack()});
        // Of a class in several groups, the worst.
        const auto place = [](const ClassSlack &s) { return std::tuple(s.endpoint, s.mm == early, s.check); };
        std::ranges::sort(out, {}, [&](const ClassSlack &s) { return std::tuple_cat(place(s), std::tuple(s.slack)); });
        const auto rest = std::ranges::unique(out, {}, place);
        out.erase(rest.begin(), rest.end());
        return out;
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
