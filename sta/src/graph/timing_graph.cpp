#include "graph/timing_graph.hpp"

#include "delaycalc/interpolated_cell.hpp"

#include <algorithm>
#include <atomic>
#include <format>
#include <functional>
#include <map>
#include <queue>
#include <tuple>
#include <utility>

namespace sta::graph
{
    bool is_check(le::LibertyTimingType type)
    {
        using T = le::LibertyTimingType;
        switch (type)
        {
        case T::SETUP_RISING:
        case T::SETUP_FALLING:
        case T::HOLD_RISING:
        case T::HOLD_FALLING:
        case T::RECOVERY_RISING:
        case T::RECOVERY_FALLING:
        case T::REMOVAL_RISING:
        case T::REMOVAL_FALLING:
        case T::SKEW_RISING:
        case T::SKEW_FALLING:
        case T::NON_SEQ_SETUP_RISING:
        case T::NON_SEQ_SETUP_FALLING:
        case T::NON_SEQ_HOLD_RISING:
        case T::NON_SEQ_HOLD_FALLING:
        case T::NOCHANGE_HIGH_HIGH:
        case T::NOCHANGE_HIGH_LOW:
        case T::NOCHANGE_LOW_HIGH:
        case T::NOCHANGE_LOW_LOW:
        case T::MIN_PULSE_WIDTH:
        case T::MINIMUM_PERIOD:
            return true;
        default:
            return false;
        }
    }

    namespace
    {
        // Timing types that make no edge and no check: clock-tree path
        // limits and retention arcs are kept in the library only.
        bool is_ignored(le::LibertyTimingType type)
        {
            using T = le::LibertyTimingType;
            return type == T::MAX_CLOCK_TREE_PATH || type == T::MIN_CLOCK_TREE_PATH || type == T::RETAINING_RISE ||
                   type == T::RETAINING_FALL;
        }

        bool is_combinational(le::LibertyTimingType type)
        {
            using T = le::LibertyTimingType;
            return type == T::COMBINATIONAL || type == T::COMBINATIONAL_RISE || type == T::COMBINATIONAL_FALL;
        }

        bool is_latch(const le::liberty::CompiledCell &cell)
        {
            return cell.register_class == le::LibertyRegisterClass::LATCH || cell.register_class == le::LibertyRegisterClass::LATCH_BANK;
        }

        void each_chunk(util::Executor *executor, std::size_t n, std::size_t grain, const std::function<void(std::size_t, std::size_t)> &fn)
        {
            if (executor)
                return executor->parallel_for(n, grain, fn);
            for (std::size_t begin = 0; begin < n; begin += grain)
                fn(begin, std::min(n, begin + grain));
        }

        // CSR offsets and entries of `items` grouped by key(item), in item order.
        template <typename Key>
        void make_csr(std::size_t groups, std::size_t items, Key key, std::vector<std::uint32_t> &offsets, std::vector<std::uint32_t> &entries,
                      auto include)
        {
            offsets.assign(groups + 1, 0);
            for (std::uint32_t i = 0; i < items; ++i)
                if (include(i))
                    ++offsets[key(i) + 1];
            for (std::size_t g = 0; g < groups; ++g)
                offsets[g + 1] += offsets[g];
            entries.assign(offsets[groups], 0);
            std::vector<std::uint32_t> next(offsets.begin(), offsets.end() - 1);
            for (std::uint32_t i = 0; i < items; ++i)
                if (include(i))
                    entries[next[key(i)]++] = i;
        }
    }

    // One per pin, two for a bidirectional one (load side first).
    void TimingGraph::add_vertices(netlist::Index pin)
    {
        const auto &pins = netlist_->pins();
        pin_vertex_.resize(pins.size());
        for (netlist::Index p = pin; p < pins.size(); ++p)
        {
            pin_vertex_[p] = static_cast<VertexId>(vertices_.size());
            vertices_.push_back(Vertex{.pin = p});
            if (pins[p].direction == netlist::PinDirection::inout)
                vertices_.push_back(Vertex{.pin = p, .driver_side = true});
            for (VertexId v = pin_vertex_[p]; v < vertices_.size(); ++v)
                set_sides(v);
        }
    }

    void TimingGraph::set_sides(VertexId v)
    {
        Vertex &vertex = vertices_[v];
        const netlist::FlatPin &pin = netlist_->pins()[vertex.pin];
        vertex.drives = pin.drives() && (vertex.driver_side || pin.direction != netlist::PinDirection::inout);
        vertex.loads = !pin.deleted && !vertex.drives;
    }

    std::pair<EdgeId, EdgeId> TimingGraph::edges_into(VertexId first, VertexId end) const
    {
        const auto from = std::ranges::lower_bound(edges_, first, {}, &Edge::to);
        return {static_cast<EdgeId>(from - edges_.begin()), static_cast<EdgeId>(std::partition_point(from, edges_.end(), [&](const Edge &e) { return e.to < end; }) - edges_.begin())};
    }

    // Net arcs into a load: from each driver of its net but itself.
    template <typename EachDriver>
    void TimingGraph::add_load(netlist::Index pin, EachDriver &each_driver, std::vector<Edge> &edges) const
    {
        const VertexId v = vertex(pin, false);
        const netlist::Index net = netlist_->pins()[pin].net;
        if (vertices_[v].loads && net != netlist::none)
            each_driver(net,
                        [&](VertexId driver)
                        {
                            if (vertices_[driver].pin != pin)
                                edges.push_back(Edge{.from = driver, .to = v, .kind = EdgeKind::net});
                        });
    }

    // The edges are numbered by the port or instance they lead into, so that
    // connecting a load to another net's driver renumbers none, and an
    // instance added last has the last ones. Checks are kept apart.
    template <typename EachDriver>
    void TimingGraph::add_instances(netlist::Index first, netlist::Index end, EachDriver &each_driver, std::vector<Edge> &edges, std::vector<CheckArc> &checks) const
    {
        const netlist::FlatNetlist &n = *netlist_;
        std::vector<netlist::Index> lib_to_flat;
        for (netlist::Index i = first; i < end; ++i)
        {
            const netlist::FlatInstance &instance = n.instances()[i];
            const auto loads = [&]
            {
                for (netlist::Index p = instance.first_pin; p < instance.first_pin + instance.pin_count; ++p)
                    add_load(p, each_driver, edges);
            };
            if (instance.black_box())
            {
                loads();
                continue;
            }
            const le::liberty::CompiledCell &cell = *instance.shape;
            // A clock-gating cell holds a latch too, but its clock goes
            // straight through to the gated clock.
            const bool data_latch = is_latch(cell) && !cell.is_clock_gate;
            lib_to_flat.assign(cell.pins.size(), netlist::none);
            for (netlist::Index p = instance.first_pin; p < instance.first_pin + instance.pin_count; ++p)
                lib_to_flat[n.pins()[p].lib_pin] = p;
            auto flat = [&](int lib_pin) { return lib_pin >= 0 ? lib_to_flat[lib_pin] : netlist::none; };
            for (std::size_t a = 0; a < cell.arcs.size(); ++a)
            {
                const le::liberty::CompiledArc &arc = cell.arcs[a];
                if (is_ignored(arc.timing_type))
                    continue;
                const netlist::Index from = flat(arc.from_pin), to = flat(arc.to_pin);
                if (to == netlist::none)
                    continue;
                if (is_check(arc.timing_type))
                {
                    checks.push_back(CheckArc{.constrained = vertex(to, false),
                                               .related = from == netlist::none ? none : vertex(from, false),
                                               .instance = i,
                                               .arc = static_cast<int>(a)});
                    continue;
                }
                if (from == netlist::none)
                    continue;
                edges.push_back(Edge{.from = arc_from_vertex(from),
                                      .to = arc_to_vertex(to),
                                      .kind = EdgeKind::cell,
                                      .arc = static_cast<int>(a),
                                      .latch_d_q = data_latch && is_combinational(arc.timing_type) &&
                                                   !cell.pins[static_cast<std::size_t>(arc.from_pin)].is_clock});
            }
            loads();
        }
    }

    void TimingGraph::index_checks()
    {
        make_csr(
            vertices_.size(), checks_.size(), [&](std::uint32_t c) { return checks_[c].constrained; }, check_offsets_, check_index_,
            [](std::uint32_t) { return true; });
    }

    bool is_delay(le::LibertyTimingType type) { return !is_check(type) && !is_ignored(type); }

    std::shared_ptr<TimingGraph> TimingGraph::build(std::shared_ptr<const netlist::FlatNetlist> netlist, util::Executor *executor)
    {
        auto graph = std::make_shared<TimingGraph>();
        graph->netlist_ = std::move(netlist);
        const netlist::FlatNetlist &n = *graph->netlist_;
        graph->add_vertices(0);

        // Each net's drivers, in pin order.
        std::vector<std::uint32_t> first_driver{0};
        std::vector<VertexId> drivers;
        for (const netlist::FlatNet &net : n.nets())
        {
            for (netlist::Index p : net.pins)
                if (const VertexId v = graph->vertex(p, true); graph->vertices_[v].drives)
                    drivers.push_back(v);
            first_driver.push_back(static_cast<std::uint32_t>(drivers.size()));
        }
        const auto each_driver = [&](netlist::Index net, auto fn)
        {
            for (std::uint32_t d = first_driver[net]; d < first_driver[net + 1]; ++d)
                fn(drivers[d]);
        };
        for (const netlist::Index p : n.ports())
            graph->add_load(p, each_driver, graph->edges_);
        // Each part of the instances makes its own lists, which are put together in order.
        struct Part
        {
            std::vector<Edge> edges;
            std::vector<CheckArc> checks;
        };
        constexpr std::size_t grain = 8192;
        std::vector<Part> parts(util::Executor::chunk_count(n.instances().size(), grain));
        each_chunk(executor, n.instances().size(), grain,
                   [&](std::size_t begin, std::size_t end)
                   {
                       Part &part = parts[begin / grain];
                       graph->add_instances(static_cast<netlist::Index>(begin), static_cast<netlist::Index>(end), each_driver, part.edges, part.checks);
                   });
        std::size_t edges = graph->edges_.size(), checks = 0;
        for (const Part &part : parts)
        {
            edges += part.edges.size();
            checks += part.checks.size();
        }
        graph->edges_.reserve(edges);
        graph->checks_.reserve(checks);
        for (Part &part : parts)
        {
            graph->edges_.insert(graph->edges_.end(), part.edges.begin(), part.edges.end());
            graph->checks_.insert(graph->checks_.end(), part.checks.begin(), part.checks.end());
            part = {};
        }
        graph->compact(executor);
        graph->index_checks();
        return graph;
    }

    std::shared_ptr<TimingGraph> TimingGraph::follow(const TimingGraph &last, std::shared_ptr<const netlist::FlatNetlist> netlist)
    {
        const auto changes = netlist::difference(last.netlist(), *netlist);
        if (!changes || !last.loop_breaks_.empty() || last.overflow_count_ + last.tombstones_ != 0 || !last.levelized())
            return nullptr;
        auto graph = std::make_shared<TimingGraph>(last);
        graph->netlist_ = std::move(netlist);
        const netlist::FlatNetlist &n = *graph->netlist_;
        std::vector<Edge> &edges = graph->edges_;
        const auto vertices = static_cast<VertexId>(changes->pins < last.pin_vertex_.size() ? last.pin_vertex_[changes->pins] : last.vertices_.size());
        graph->vertices_.resize(vertices);
        graph->pin_vertex_.resize(changes->pins);
        const auto first_edge = std::ranges::partition_point(edges, [&](const Edge &e) { return e.to < vertices; });
        const auto kept_edges = static_cast<EdgeId>(first_edge - edges.begin());
        edges.erase(first_edge, edges.end());
        auto &checks = graph->checks_;
        const std::size_t old_checks = checks.size();
        checks.erase(std::ranges::partition_point(checks, [&](const CheckArc &c) { return c.instance < changes->instances; }), checks.end());
        const std::size_t kept_checks = checks.size();
        graph->add_vertices(changes->pins);
        for (std::size_t e = kept_edges; e < last.edges_.size(); ++e)
            graph->removed_ -= last.edges_[e].removed;

        std::unordered_map<netlist::Index, std::vector<VertexId>> drivers;
        const auto each_driver = [&](netlist::Index net, auto fn)
        {
            const auto [it, added] = drivers.try_emplace(net);
            if (added)
                for (const netlist::Index p : n.nets()[net].pins)
                    if (const VertexId v = graph->vertex(p, true); graph->vertices_[v].drives)
                        it->second.push_back(v);
            for (const VertexId v : it->second)
                fn(v);
        };
        const auto set_removed = [&](EdgeId e, bool removed)
        {
            graph->removed_ += removed;
            graph->removed_ -= std::exchange(edges[e].removed, removed);
        };
        std::vector<VertexId> changed;
        // A deleted leaf leaves its vertices and edges, for when it is brought back.
        for (const netlist::Index i : changes->other_instances)
        {
            const netlist::FlatInstance &instance = n.instances()[i];
            if (instance.pin_count == 0)
                continue;
            const VertexId first = graph->pin_vertex_[instance.first_pin], end = graph->vertex(instance.first_pin + instance.pin_count - 1, true) + 1;
            std::vector<Edge> own;
            std::vector<CheckArc> own_checks;
            const auto no_driver = [](netlist::Index, auto) {};
            if (!instance.deleted())
                graph->add_instances(i, i + 1, no_driver, own, own_checks);
            std::size_t cell_edges = 0;
            const auto [begin, past] = last.edges_into(first, end);
            for (EdgeId e = begin; e < past; ++e)
                if (edges[e].kind == EdgeKind::cell)
                {
                    if (edges[e].latch_d_q)
                        return nullptr;
                    ++cell_edges;
                    set_removed(e, instance.deleted());
                }
            if (!own_checks.empty() || (!instance.deleted() && own.size() != cell_edges))
                return nullptr;
            for (VertexId v = first; v < end; ++v)
            {
                if (!last.checks_at(v).empty())
                    return nullptr;
                graph->set_sides(v);
                changed.push_back(v);
            }
        }
        // The edges into a load that was there before, which keep their numbers; those
        // of drivers that are gone wait for others.
        std::vector<EdgeId> into;
        std::vector<VertexId> from;
        const auto reload = [&](netlist::Index pin)
        {
            if (pin >= changes->pins)
                return true;
            const VertexId v = graph->vertex(pin, false);
            into.clear();
            const netlist::Index leaf = n.pins()[pin].instance;
            const auto [begin, past] = leaf == netlist::none
                                           ? last.edges_into(v, v + 1)
                                           : last.edges_into(graph->pin_vertex_[n.instances()[leaf].first_pin],
                                                             graph->vertex(n.instances()[leaf].first_pin + n.instances()[leaf].pin_count - 1, true) + 1);
            for (EdgeId e = begin; e < past; ++e)
                if (edges[e].kind == EdgeKind::net && edges[e].to == v)
                    into.push_back(e);
            from.clear();
            if (const netlist::Index net = n.pins()[pin].net; net != netlist::none && graph->vertices_[v].loads)
                each_driver(net,
                            [&](VertexId driver)
                            {
                                if (graph->vertices_[driver].pin != pin)
                                    from.push_back(driver);
                            });
            if (into.size() < from.size())
                return false;
            for (std::size_t i = 0; i < into.size(); ++i)
            {
                set_removed(into[i], i >= from.size());
                edges[into[i]].from = i < from.size() ? from[i] : v; // (its old driver may not exist)
            }
            changed.push_back(v);
            return true;
        };
        // (A pin moved off every net isn't in one with other pins now.)
        for (const netlist::Index pin : changes->moved_pins)
            if (!reload(pin))
                return nullptr;
        for (const netlist::Index net : changes->other_nets)
            for (const netlist::Index pin : n.nets()[net].pins)
                if (!reload(pin))
                    return nullptr;
        graph->add_instances(changes->instances, static_cast<netlist::Index>(n.instances().size()), each_driver, graph->edges_, graph->checks_);

        const bool moved = !changed.empty() || edges.size() != last.edges_.size() || kept_edges != last.edges_.size() || graph->vertices_.size() != last.vertices_.size();
        if (moved)
            graph->compact();
        if (moved || kept_checks != old_checks || checks.size() != old_checks)
            graph->index_checks();
        refit(graph->level_, vertices, graph->vertices_.size());
        for (VertexId v = vertices; v < graph->vertices_.size(); ++v)
            changed.push_back(v);
        return graph->relevelize(changed) ? graph : nullptr;
    }

    std::size_t TimingGraph::live_vertices() const
    {
        return static_cast<std::size_t>(std::ranges::count_if(vertices_, [](const Vertex &v) { return v.drives || v.loads; }));
    }

    GraphStats TimingGraph::stats() const
    {
        GraphStats stats{.vertices = live_vertices(), .checks = checks_.size()};
        for (const Edge &edge : edges_)
        {
            if (edge.removed)
                continue;
            (edge.kind == EdgeKind::cell ? stats.cell_edges : stats.net_edges) += 1;
            stats.latch_edges += edge.latch_d_q;
        }
        return stats;
    }

    VertexId TimingGraph::vertex(netlist::Index pin, bool driver_side) const
    {
        if (pin >= pin_vertex_.size())
            return none;
        const VertexId v = pin_vertex_[pin];
        return driver_side && netlist_->pins()[pin].direction == netlist::PinDirection::inout ? v + 1 : v;
    }

    std::vector<EdgeId> TimingGraph::out_edges(VertexId v) const
    {
        std::vector<EdgeId> out;
        for_each_out(v, [&](EdgeId e) { out.push_back(e); });
        return out;
    }

    std::vector<EdgeId> TimingGraph::in_edges(VertexId v) const
    {
        std::vector<EdgeId> out;
        for_each_in(v, [&](EdgeId e) { out.push_back(e); });
        return out;
    }

    std::span<const std::uint32_t> TimingGraph::checks_at(VertexId v) const
    {
        return std::span<const std::uint32_t>(check_index_).subspan(check_offsets_[v], check_offsets_[v + 1] - check_offsets_[v]);
    }

    EdgeId TimingGraph::add_edge(Edge edge)
    {
        const EdgeId id = static_cast<EdgeId>(edges_.size());
        edge.removed = false;
        edges_.push_back(edge);
        out_overflow_[edge.from].push_back(id);
        in_overflow_[edge.to].push_back(id);
        ++overflow_count_;
        if ((overflow_count_ + tombstones_) * 20 > edges_.size())
            compact();
        return id;
    }

    void TimingGraph::remove_edge(EdgeId edge)
    {
        if (edge >= edges_.size() || edges_[edge].removed)
            return;
        edges_[edge].removed = true;
        ++removed_;
        ++tombstones_;
        if ((overflow_count_ + tombstones_) * 20 > edges_.size())
            compact();
    }

    void TimingGraph::compact() { compact(nullptr); }

    void TimingGraph::compact(util::Executor *executor)
    {
        auto live = [&](std::uint32_t e) { return !edges_[e].removed; };
        each_chunk(executor, 2, 1,
                   [&](std::size_t begin, std::size_t end)
                   {
                       for (std::size_t side = begin; side < end; ++side)
                           if (side == 0)
                               make_csr(vertices_.size(), edges_.size(), [&](std::uint32_t e) { return edges_[e].from; }, out_offsets_, out_edges_, live);
                           else
                               make_csr(vertices_.size(), edges_.size(), [&](std::uint32_t e) { return edges_[e].to; }, in_offsets_, in_edges_, live);
                   });
        out_overflow_.clear();
        in_overflow_.clear();
        overflow_count_ = 0;
        tombstones_ = 0;
    }

    bool TimingGraph::is_delay_edge(EdgeId edge, std::span<const std::uint8_t> disabled) const
    {
        const Edge &e = edges_[edge];
        return !e.removed && !e.latch_d_q && !e.loop_break && !(edge < disabled.size() && disabled[edge]);
    }

    namespace
    {
        // Strongly connected components with more than one vertex, or one
        // with an edge to itself, over the edges `usable` allows (iterative
        // Tarjan). Each component's vertices are sorted.
        template <typename Graph, typename Usable>
        std::vector<std::vector<VertexId>> cycles(const Graph &graph, std::size_t vertex_count, Usable usable)
        {
            constexpr std::uint32_t unvisited = none;
            std::vector<std::uint32_t> index(vertex_count, unvisited), low(vertex_count, 0);
            std::vector<std::uint8_t> on_stack(vertex_count, 0);
            std::vector<VertexId> stack;
            std::vector<std::vector<VertexId>> out;
            std::uint32_t next = 0;
            struct Frame
            {
                VertexId v;
                std::vector<VertexId> successors;
                std::size_t i;
            };
            std::vector<Frame> frames;
            for (VertexId root = 0; root < vertex_count; ++root)
            {
                if (index[root] != unvisited)
                    continue;
                auto enter = [&](VertexId v)
                {
                    index[v] = low[v] = next++;
                    stack.push_back(v);
                    on_stack[v] = 1;
                    Frame frame{v, {}, 0};
                    graph.for_each_out(v, [&](EdgeId e) {
                        if (usable(e))
                            frame.successors.push_back(graph.edges()[e].to);
                    });
                    frames.push_back(std::move(frame));
                };
                enter(root);
                while (!frames.empty())
                {
                    Frame &frame = frames.back();
                    if (frame.i < frame.successors.size())
                    {
                        const VertexId w = frame.successors[frame.i++];
                        if (index[w] == unvisited)
                            enter(w);
                        else if (on_stack[w])
                            low[frame.v] = std::min(low[frame.v], index[w]);
                        continue;
                    }
                    const VertexId v = frame.v;
                    const bool self = std::ranges::find(frame.successors, v) != frame.successors.end();
                    frames.pop_back();
                    if (!frames.empty())
                        low[frames.back().v] = std::min(low[frames.back().v], low[v]);
                    if (low[v] != index[v])
                        continue;
                    std::vector<VertexId> component;
                    VertexId w;
                    do
                    {
                        w = stack.back();
                        stack.pop_back();
                        on_stack[w] = 0;
                        component.push_back(w);
                    } while (w != v);
                    if (component.size() > 1 || self)
                    {
                        std::ranges::sort(component);
                        out.push_back(std::move(component));
                    }
                }
            }
            return out;
        }
    }

    void TimingGraph::levelize(std::span<const std::uint8_t> disabled, util::MessageLog *messages, util::Executor *executor)
    {
        for (Edge &edge : edges_)
            edge.loop_break = false;
        loop_breaks_.clear();
        auto usable = [&](EdgeId e) { return is_delay_edge(e, disabled); };

        // Break loops until there are none: each pass breaks one edge per
        // component, the lowest-id edge entering its lowest-id vertex from inside.
        if (!find_levels(disabled, executor))
        {
            for (;;)
            {
                const auto components = cycles(*this, vertices_.size(), usable);
                if (components.empty())
                    break;
                for (const std::vector<VertexId> &component : components)
                {
                    const VertexId lowest = component.front();
                    EdgeId chosen = none;
                    for_each_in(lowest, [&](EdgeId e) {
                        if (usable(e) && std::ranges::binary_search(component, edges_[e].from))
                            chosen = std::min(chosen, e);
                    });
                    edges_[chosen].loop_break = true;
                    loop_breaks_.push_back(LoopBreak{.edge = chosen, .vertices = component});
                }
            }
            find_levels(disabled, executor);
        }
        if (messages)
            report_loops(*messages);
        index_levels();
    }

    // A vertex's level is the longest path to it from a source, so a level's vertices
    // are those whose last edge in comes from the level before it.
    bool TimingGraph::find_levels(std::span<const std::uint8_t> disabled, util::Executor *executor)
    {
        constexpr std::size_t grain = 4096;
        const std::size_t vertices = vertices_.size();
        std::vector<std::uint32_t> pending(vertices, 0);
        level_.assign(vertices, 0);
        std::vector<std::vector<VertexId>> found;
        // Puts what the chunks found together, in order.
        const auto gather = [&]
        {
            std::vector<VertexId> all;
            for (const std::vector<VertexId> &part : found)
                all.insert(all.end(), part.begin(), part.end());
            return all;
        };
        found.resize(util::Executor::chunk_count(vertices, grain));
        each_chunk(executor, vertices, grain,
                   [&](std::size_t begin, std::size_t end)
                   {
                       for (std::size_t v = begin; v < end; ++v)
                       {
                           for_each_in(static_cast<VertexId>(v), [&](EdgeId e) { pending[v] += is_delay_edge(e, disabled); });
                           if (pending[v] == 0)
                               found[begin / grain].push_back(static_cast<VertexId>(v));
                       }
                   });
        std::size_t done = 0;
        std::vector<VertexId> ready = gather();
        for (std::uint32_t level = 0; !ready.empty(); ++level)
        {
            done += ready.size();
            found.assign(util::Executor::chunk_count(ready.size(), grain), {});
            each_chunk(ready.size() > grain ? executor : nullptr, ready.size(), grain,
                       [&](std::size_t begin, std::size_t end)
                       {
                           for (std::size_t i = begin; i < end; ++i)
                           {
                               level_[ready[i]] = level;
                               for_each_out(ready[i],
                                            [&](EdgeId e)
                                            {
                                                const VertexId to = edges_[e].to;
                                                if (is_delay_edge(e, disabled) && std::atomic_ref(pending[to]).fetch_sub(1, std::memory_order_relaxed) == 1)
                                                    found[begin / grain].push_back(to);
                                            });
                           }
                       });
            ready = gather();
        }
        return done == vertices;
    }

    void TimingGraph::index_levels()
    {
        std::uint32_t levels = 0;
        for (std::uint32_t l : level_)
            levels = std::max(levels, l + 1);
        make_csr(levels, vertices_.size(), [&](std::uint32_t v) { return level_[v]; }, level_offsets_, level_vertices_,
                 [](std::uint32_t) { return true; });
    }

    bool TimingGraph::relevelize(std::span<const VertexId> changed)
    {
        // The lowest level first, so that few are worked out twice. Around a loop they
        // would go up for ever.
        using Entry = std::pair<std::uint32_t, VertexId>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> next;
        for (const VertexId v : changed)
            next.push({level_[v], v});
        const std::size_t most = changed.size() + 2 * vertices_.size();
        for (std::size_t done = 0; !next.empty(); ++done)
        {
            if (done > most)
                return false;
            const VertexId v = next.top().second;
            next.pop();
            std::uint32_t level = 0;
            for_each_in(v,
                        [&](EdgeId e)
                        {
                            if (is_delay_edge(e))
                                level = std::max(level, level_[edges_[e].from] + 1);
                        });
            if (std::exchange(level_[v], level) == level)
                continue;
            for_each_out(v,
                         [&](EdgeId e)
                         {
                             if (is_delay_edge(e))
                                 next.push({level_[edges_[e].to], edges_[e].to});
                         });
        }
        index_levels();
        return true;
    }

    void GraphChanges::add(const GraphChanges &more)
    {
        if (!more.any())
            return;
        const auto join = [](auto &to, const auto &from, std::uint32_t kept)
        {
            to.insert(to.end(), from.begin(), from.end());
            std::erase_if(to, [&](std::uint32_t i) { return i >= kept; });
        };
        instances = std::min(instances, more.instances);
        pins = std::min(pins, more.pins);
        nets = std::min(nets, more.nets);
        vertices = std::min(vertices, more.vertices);
        edges = std::min(edges, more.edges);
        checks = std::min(checks, more.checks);
        join(other_edges, more.other_edges, edges);
        join(drivers, more.drivers, vertices);
        join(moved_pins, more.moved_pins, pins);
        join(other_nets, more.other_nets, nets);
        const auto merge = [&](auto &to, const auto &from, std::uint32_t kept)
        {
            join(to, from, kept);
            std::ranges::sort(to);
            const auto again = std::ranges::unique(to);
            to.erase(again.begin(), again.end());
        };
        merge(gone_instances, more.gone_instances, instances);
        merge(gone_vertices, more.gone_vertices, vertices);
        merge(gone_edges, more.gone_edges, edges);
    }

    std::optional<GraphChanges> difference(const TimingGraph &a, const TimingGraph &b)
    {
        GraphChanges out;
        if (&a == &b)
            return out;
        auto pins = netlist::difference(a.netlist(), b.netlist());
        if (!pins)
            return std::nullopt;
        out.instances = pins->instances;
        out.pins = pins->pins;
        out.nets = pins->nets;
        out.moved_pins = std::move(pins->moved_pins);
        out.other_nets = std::move(pins->other_nets);
        out.gone_instances = std::move(pins->other_instances);
        for (const netlist::Index i : out.gone_instances)
            if (const netlist::FlatInstance &instance = b.netlist().instances()[i]; instance.pin_count != 0)
                for (VertexId v = b.vertex(instance.first_pin); v <= b.vertex(instance.first_pin + instance.pin_count - 1, true); ++v)
                    out.gone_vertices.push_back(v);
        const auto vertices_of = [&](const TimingGraph &g)
        { return out.pins < g.netlist().pins().size() ? g.vertex(out.pins) : static_cast<VertexId>(g.vertices().size()); };
        out.vertices = std::min(vertices_of(a), vertices_of(b));

        const auto &x = a.edges(), &y = b.edges();
        const auto driver = [&](VertexId v)
        {
            if (v < out.vertices)
                out.drivers.push_back(v);
        };
        EdgeId e = 0;
        for (; e < std::min(x.size(), y.size()); ++e)
        {
            const Edge &s = x[e], &t = y[e];
            if (s.to != t.to || s.to >= out.vertices || s.kind != t.kind || s.arc != t.arc)
                break;
            if (s.latch_d_q != t.latch_d_q || s.loop_break != t.loop_break)
                return std::nullopt;
            // (A driver with the same number may be another one.)
            if (s.removed == t.removed && (s.removed || (s.from == t.from && s.from < out.vertices)))
                continue;
            out.other_edges.push_back(e);
            if (s.removed != t.removed)
                out.gone_edges.push_back(e);
            for (const Edge *edge : {&s, &t})
                if (!edge->removed)
                    driver(edge->from);
        }
        out.edges = e;
        // (A pin with more or fewer drivers renumbers the edges after its own.)
        for (const auto *edges : {&x, &y})
            if (e < edges->size() && (*edges)[e].to < out.vertices)
                return std::nullopt;
        for (const auto *edges : {&x, &y})
            for (EdgeId i = e; i < edges->size(); ++i)
                if (!(*edges)[i].removed)
                    driver((*edges)[i].from);
        const auto same = [&](const CheckArc &s, const CheckArc &t)
        { return s.instance == t.instance && s.instance < out.instances && s.constrained == t.constrained && s.related == t.related && s.arc == t.arc; };
        std::uint32_t c = 0;
        while (c < std::min(a.checks().size(), b.checks().size()) && same(a.checks()[c], b.checks()[c]))
            ++c;
        for (const TimingGraph *g : {&a, &b})
            if (c < g->checks().size() && g->checks()[c].instance < out.instances)
                return std::nullopt;
        out.checks = c;
        return out;
    }

    void TimingGraph::report_loops(util::MessageLog &messages) const
    {
        for (const LoopBreak &loop : loop_breaks_)
        {
            std::string pins;
            for (std::size_t i = 0; i < loop.vertices.size() && i < 10; ++i)
                pins += (i ? ", " : "") + netlist_->pin_name(vertices_[loop.vertices[i]].pin);
            if (loop.vertices.size() > 10)
                pins += ", ...";
            messages.report("STA-GRF-005", util::Severity::warning,
                            std::format("combinational loop through {} pins ({}) broken at {} -> {}", loop.vertices.size(), pins,
                                        netlist_->pin_name(vertices_[edges_[loop.edge].from].pin),
                                        netlist_->pin_name(vertices_[edges_[loop.edge].to].pin)));
        }
    }

    std::span<const VertexId> TimingGraph::level_vertices(std::uint32_t level) const
    {
        return std::span<const VertexId>(level_vertices_).subspan(level_offsets_[level], level_offsets_[level + 1] - level_offsets_[level]);
    }

    namespace
    {
        // Binds leaves in one corner's libraries, and counts what they lack.
        class Binder
        {
        public:
            // No libraries: the leaves' own cells.
            explicit Binder(const std::vector<const le::liberty::CompiledLibrary *> &libraries) : libraries_(libraries) {}

            // The leaf's cell here, by name, from the first library that has it.
            std::pair<const le::liberty::CompiledCell *, const le::liberty::CompiledLibrary *> cell(const netlist::LeafCells::Leaf &leaf)
            {
                if (!leaf.cell || libraries_.empty())
                    return {leaf.cell, leaf.library};
                for (const le::liberty::CompiledLibrary *library : libraries_)
                    if (const le::liberty::CompiledCell *found = library->cell(leaf.cell->name))
                    {
                        ++maps_[{leaf.cell, found}].instances;
                        return {found, library};
                    }
                ++missing_cells_[leaf.cell->name];
                return {nullptr, nullptr};
            }

            // Another leaf that has `here`.
            void count(const netlist::LeafCells::Leaf &leaf, const le::liberty::CompiledCell *here) { ++maps_[{leaf.cell, here}].instances; }

            // Arc `index` of a leaf's own cell in the one it has here, or -1.
            int arc(const le::liberty::CompiledCell *own, const le::liberty::CompiledCell *here, int index)
            {
                if (index < 0 || !here)
                    return -1;
                if (own == here)
                    return index;
                ArcMap &map = maps_[{own, here}];
                if (!map.made)
                    make(map, *own, *here);
                return map.arcs[static_cast<std::size_t>(index)];
            }

            void report(std::size_t corner, util::MessageLog &messages)
            {
                for (const auto &[name, count] : missing_cells_)
                    messages.report("STA-GRF-003", util::Severity::warning,
                                    std::format("corner {}: no library has cell {} ({} instance{}); its arcs are disabled in this corner", corner,
                                                name, count, count == 1 ? "" : "s"));
                for (auto &[cells, map] : maps_)
                {
                    if (!map.made && cells.first != cells.second)
                        make(map, *cells.first, *cells.second);
                    for (const std::string &arc : map.missing)
                        messages.report("STA-GRF-004", util::Severity::warning,
                                        std::format("corner {}: cell {} has no arc {}; disabled on {} instance{} in this corner", corner,
                                                    cells.second->name, arc, map.instances, map.instances == 1 ? "" : "s"));
                }
            }

        private:
            // A leaf's own cell's arcs -> those of its cell here.
            struct ArcMap
            {
                bool made = false;
                std::vector<int> arcs;
                std::vector<std::string> missing;
                std::size_t instances = 0;
            };

            static void make(ArcMap &map, const le::liberty::CompiledCell &own, const le::liberty::CompiledCell &here)
            {
                map.made = true;
                auto pin_name = [](const le::liberty::CompiledCell &owner, int pin) { return pin >= 0 ? owner.pins[pin].name : std::string(); };
                using Key = std::tuple<std::string, std::string, le::LibertyTimingType, std::string, le::LibertyTimingSense>;
                // A check's timing_sense means nothing, and libraries differ on it.
                auto key = [&](const le::liberty::CompiledCell &owner, const le::liberty::CompiledArc &arc)
                {
                    return Key{pin_name(owner, arc.from_pin), pin_name(owner, arc.to_pin), arc.timing_type, arc.when,
                               is_check(arc.timing_type) ? le::LibertyTimingSense{} : arc.timing_sense};
                };
                std::map<Key, std::vector<int>> candidates;
                for (std::size_t a = 0; a < here.arcs.size(); ++a)
                    candidates[key(here, here.arcs[a])].push_back(static_cast<int>(a));
                std::map<Key, std::size_t> used;
                for (const le::liberty::CompiledArc &arc : own.arcs)
                {
                    const Key k = key(own, arc);
                    const std::size_t nth = used[k]++;
                    auto found = candidates.find(k);
                    if (found != candidates.end() && nth < found->second.size())
                    {
                        map.arcs.push_back(found->second[nth]);
                        continue;
                    }
                    map.arcs.push_back(-1);
                    std::string text = std::format("{}->{} {}", std::get<0>(k), std::get<1>(k), le::to_string(arc.timing_type));
                    if (!arc.when.empty())
                        text += std::format(" when {}", arc.when);
                    map.missing.push_back(std::move(text));
                }
            }

            const std::vector<const le::liberty::CompiledLibrary *> &libraries_;
            std::map<std::string, std::size_t, std::less<>> missing_cells_;
            std::map<std::pair<const le::liberty::CompiledCell *, const le::liberty::CompiledCell *>, ArcMap> maps_;
        };
    }

    namespace
    {
        // A binding's arcs, copied when one's place in its cell differs or for another size.
        class ArcPatch
        {
        public:
            explicit ArcPatch(std::shared_ptr<const std::vector<int>> &shared) : shared_(shared) {}

            void resize(std::uint32_t kept, std::size_t size)
            {
                if (kept >= size && shared_->size() == size)
                    return;
                refit(copy(), kept, size, -1);
            }
            void put(std::uint32_t at, int arc)
            {
                if ((*shared_)[at] != arc)
                    copy()[at] = arc;
            }

        private:
            std::shared_ptr<const std::vector<int>> &shared_;
            std::shared_ptr<std::vector<int>> own_;

            std::vector<int> &copy()
            {
                if (!own_)
                    shared_ = own_ = std::make_shared<std::vector<int>>(*shared_);
                return *own_;
            }
        };

        // The arcs of a leaf whose cell is `here`.
        void bind_arcs(const TimingGraph &graph, netlist::Index leaf, const le::liberty::CompiledCell *own, const le::liberty::CompiledCell *here, Binder &binder, ArcPatch &edges, ArcPatch &checks)
        {
            const netlist::FlatInstance &instance = graph.netlist().instances()[leaf];
            for (netlist::Index p = instance.first_pin; p < instance.first_pin + instance.pin_count; ++p)
            {
                const VertexId load = graph.vertex(p, false), driver = graph.vertex(p, true);
                for (VertexId v = load; v <= driver; ++v)
                {
                    graph.for_each_in(v,
                                      [&](EdgeId e)
                                      {
                                          if (graph.edges()[e].kind == EdgeKind::cell)
                                              edges.put(e, binder.arc(own, here, graph.edges()[e].arc));
                                      });
                    for (const std::uint32_t c : graph.checks_at(v))
                        checks.put(c, binder.arc(own, here, graph.checks()[c].arc));
                }
            }
        }
    }

    std::vector<CornerBinding> bind_corners(const TimingGraph &graph, std::shared_ptr<const netlist::LeafCells> leaves,
                                            const std::vector<std::vector<const le::liberty::CompiledLibrary *>> &corners,
                                            util::MessageLog *messages)
    {
        const netlist::FlatNetlist &n = graph.netlist();
        std::vector<CornerBinding> out;
        for (std::size_t c = 0; c < corners.size(); ++c)
        {
            CornerBinding binding{.leaves = leaves};
            Binder binder(corners[c]);
            binding.cells.reserve(leaves->leaves.size());
            binding.libraries.reserve(leaves->leaves.size());
            for (const netlist::LeafCells::Leaf &leaf : leaves->leaves)
            {
                const auto [cell, library] = binder.cell(leaf);
                binding.cells.push_back(cell);
                binding.libraries.push_back(library);
            }
            const auto arc = [&](netlist::Index instance, int index) { return binder.arc(leaves->leaves[instance].cell, binding.cells[instance], index); };
            std::vector<int> edges, checks;
            edges.reserve(graph.edges().size());
            checks.reserve(graph.checks().size());
            for (const Edge &edge : graph.edges())
                edges.push_back(edge.kind == EdgeKind::cell ? arc(n.pins()[graph.vertices()[edge.to].pin].instance, edge.arc) : -1);
            for (const CheckArc &check : graph.checks())
                checks.push_back(arc(check.instance, check.arc));
            binding.edge_arcs = std::make_shared<const std::vector<int>>(std::move(edges));
            binding.check_arcs = std::make_shared<const std::vector<int>>(std::move(checks));
            if (messages)
                binder.report(c, *messages);
            out.push_back(std::move(binding));
        }
        return out;
    }

    CornerBinding rebind(const CornerBinding &previous, const TimingGraph &graph, std::shared_ptr<const netlist::LeafCells> leaves,
                         const std::vector<const le::liberty::CompiledLibrary *> &libraries, util::MessageLog *messages, const GraphChanges &changes)
    {
        CornerBinding out = previous;
        Binder binder(libraries);
        ArcPatch edges(out.edge_arcs), checks(out.check_arcs);
        edges.resize(changes.edges, graph.edges().size());
        checks.resize(changes.checks, graph.checks().size());
        const std::size_t size = leaves->leaves.size();
        refit(out.cells, changes.instances, size);
        refit(out.libraries, changes.instances, size);
        for (netlist::Index i = 0; i < size; ++i)
        {
            const netlist::LeafCells::Leaf &leaf = leaves->leaves[i];
            if (i < changes.instances && leaf.cell == previous.leaves->leaves[i].cell)
                continue;
            std::tie(out.cells[i], out.libraries[i]) = binder.cell(leaf);
            bind_arcs(graph, i, leaf.cell, out.cells[i], binder, edges, checks);
        }
        out.leaves = std::move(leaves);
        if (messages)
            binder.report(0, *messages);
        return out;
    }

    const le::liberty::CompiledCell *CornerBinding::library_cell(netlist::Index leaf) const
    {
        const delaycalc::InterpolatedCell *made = interpolated ? interpolated->find(cells[leaf]) : nullptr;
        return made ? &made->below() : cells[leaf];
    }

    CornerBinding with_cells(const CornerBinding &corner, const TimingGraph &graph, std::span<const BoundCell> cells, util::MessageLog *messages)
    {
        CornerBinding out = corner;
        const std::vector<const le::liberty::CompiledLibrary *> none;
        Binder binder(none);
        ArcPatch edges(out.edge_arcs), checks(out.check_arcs);
        for (netlist::Index i = 0; i < cells.size(); ++i)
        {
            if (!cells[i].cell || cells[i].cell == corner.cells[i])
                continue;
            const netlist::LeafCells::Leaf &leaf = corner.leaves->leaves[i];
            binder.count(leaf, cells[i].cell);
            out.cells[i] = cells[i].cell;
            out.libraries[i] = cells[i].library;
            bind_arcs(graph, i, leaf.cell, out.cells[i], binder, edges, checks);
        }
        if (messages)
            binder.report(0, *messages);
        return out;
    }

    std::optional<std::vector<netlist::Index>> rebound_leaves(const CornerBinding &a, const CornerBinding &b, const GraphChanges &changes)
    {
        const auto same_enabled = [](const auto &x, const auto &y, std::uint32_t kept, std::span<const std::uint32_t> gone)
        {
            const std::size_t m = std::min<std::size_t>(x->size(), kept), n = std::min<std::size_t>(y->size(), kept);
            if (x == y)
                return true;
            if (m != n)
                return false;
            for (std::uint32_t i = 0; i < m; ++i)
                if (((*x)[i] < 0) != ((*y)[i] < 0) && !std::ranges::binary_search(gone, i))
                    return false;
            return true;
        };
        const std::size_t kept = std::min<std::size_t>(a.cells.size(), changes.instances);
        if (kept != std::min<std::size_t>(b.cells.size(), changes.instances) || !same_enabled(a.edge_arcs, b.edge_arcs, changes.edges, changes.gone_edges) ||
            !same_enabled(a.check_arcs, b.check_arcs, changes.checks, {}))
            return std::nullopt;
        std::vector<netlist::Index> out;
        for (netlist::Index i = 0; i < kept; ++i)
            if (a.cells[i] != b.cells[i] || a.libraries[i] != b.libraries[i])
                out.push_back(i);
        return out;
    }
}
