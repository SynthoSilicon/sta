#include "graph/timing_graph.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <tuple>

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

        bool is_latch(const liberty::CompiledCell &cell)
        {
            return cell.register_class == le::LibertyRegisterClass::LATCH || cell.register_class == le::LibertyRegisterClass::LATCH_BANK;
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

    std::shared_ptr<TimingGraph> TimingGraph::build(std::shared_ptr<const netlist::FlatNetlist> netlist)
    {
        auto graph = std::make_shared<TimingGraph>();
        graph->netlist_ = std::move(netlist);
        const netlist::FlatNetlist &n = *graph->netlist_;
        using netlist::PinDirection;

        // Vertices: one per pin, two for a bidirectional one (load side first).
        graph->pin_vertex_.resize(n.pins().size());
        for (netlist::Index p = 0; p < n.pins().size(); ++p)
        {
            const netlist::FlatPin &pin = n.pins()[p];
            graph->pin_vertex_[p] = static_cast<VertexId>(graph->vertices_.size());
            if (pin.direction == PinDirection::inout)
            {
                graph->vertices_.push_back(Vertex{.pin = p, .driver_side = false, .drives = false, .loads = true});
                graph->vertices_.push_back(Vertex{.pin = p, .driver_side = true, .drives = true, .loads = false});
                continue;
            }
            const bool drives = pin.drives();
            graph->vertices_.push_back(Vertex{.pin = p, .drives = drives, .loads = !drives});
        }

        // Cell arcs, and checks apart.
        std::vector<netlist::Index> lib_to_flat;
        for (netlist::Index i = 0; i < n.instances().size(); ++i)
        {
            const netlist::FlatInstance &instance = n.instances()[i];
            if (instance.black_box())
                continue;
            const liberty::CompiledCell &cell = *instance.cell;
            // A clock-gating cell holds a latch too, but its clock goes
            // straight through to the gated clock.
            const bool data_latch = is_latch(cell) && !cell.is_clock_gate;
            lib_to_flat.assign(cell.pins.size(), netlist::none);
            for (netlist::Index p = instance.first_pin; p < instance.first_pin + instance.pin_count; ++p)
                lib_to_flat[n.pins()[p].lib_pin] = p;
            auto flat = [&](int lib_pin) { return lib_pin >= 0 ? lib_to_flat[lib_pin] : netlist::none; };
            for (std::size_t a = 0; a < cell.arcs.size(); ++a)
            {
                const liberty::CompiledArc &arc = cell.arcs[a];
                if (is_ignored(arc.timing_type))
                    continue;
                const netlist::Index from = flat(arc.from_pin), to = flat(arc.to_pin);
                if (to == netlist::none)
                    continue;
                if (is_check(arc.timing_type))
                {
                    graph->checks_.push_back(CheckArc{.constrained = graph->vertex(to, false),
                                                      .related = from == netlist::none ? none : graph->vertex(from, false),
                                                      .instance = i,
                                                      .arc = static_cast<int>(a)});
                    continue;
                }
                if (from == netlist::none)
                    continue;
                graph->edges_.push_back(Edge{.from = graph->arc_from_vertex(from),
                                             .to = graph->arc_to_vertex(to),
                                             .kind = EdgeKind::cell,
                                             .arc = static_cast<int>(a),
                                             .latch_d_q = data_latch && is_combinational(arc.timing_type) &&
                                                          !cell.pins[static_cast<std::size_t>(arc.from_pin)].is_clock});
            }
        }

        // Net arcs: each driver to each load of the net (not to itself).
        std::vector<VertexId> drivers, loads;
        for (const netlist::FlatNet &net : n.nets())
        {
            drivers.clear();
            loads.clear();
            for (netlist::Index p : net.pins)
            {
                const VertexId first = graph->pin_vertex_[p];
                const bool bidi = n.pins()[p].direction == PinDirection::inout;
                for (VertexId v = first; v < first + (bidi ? 2 : 1); ++v)
                {
                    if (graph->vertices_[v].drives)
                        drivers.push_back(v);
                    if (graph->vertices_[v].loads)
                        loads.push_back(v);
                }
            }
            for (VertexId d : drivers)
                for (VertexId l : loads)
                    if (graph->vertices_[d].pin != graph->vertices_[l].pin)
                        graph->edges_.push_back(Edge{.from = d, .to = l, .kind = EdgeKind::net});
        }

        graph->compact();
        make_csr(
            graph->vertices_.size(), graph->checks_.size(), [&](std::uint32_t c) { return graph->checks_[c].constrained; }, graph->check_offsets_,
            graph->check_index_, [](std::uint32_t) { return true; });
        return graph;
    }

    GraphStats TimingGraph::stats() const
    {
        GraphStats stats{.vertices = vertices_.size(), .checks = checks_.size()};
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
        ++tombstones_;
        if ((overflow_count_ + tombstones_) * 20 > edges_.size())
            compact();
    }

    void TimingGraph::compact()
    {
        auto live = [&](std::uint32_t e) { return !edges_[e].removed; };
        make_csr(vertices_.size(), edges_.size(), [&](std::uint32_t e) { return edges_[e].from; }, out_offsets_, out_edges_, live);
        make_csr(vertices_.size(), edges_.size(), [&](std::uint32_t e) { return edges_[e].to; }, in_offsets_, in_edges_, live);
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

    void TimingGraph::levelize(std::span<const std::uint8_t> disabled, util::MessageLog *messages)
    {
        for (Edge &edge : edges_)
            edge.loop_break = false;
        loop_breaks_.clear();
        auto usable = [&](EdgeId e) { return is_delay_edge(e, disabled); };

        // Break loops until there are none: each pass breaks one edge per
        // component, the lowest-id edge entering its lowest-id vertex from inside.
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
        if (messages)
            report_loops(*messages);

        // Kahn: a vertex's level is the longest path to it from a source.
        std::vector<std::uint32_t> pending(vertices_.size(), 0);
        for (EdgeId e = 0; e < edges_.size(); ++e)
            if (usable(e))
                ++pending[edges_[e].to];
        level_.assign(vertices_.size(), 0);
        std::vector<VertexId> ready;
        for (VertexId v = 0; v < vertices_.size(); ++v)
            if (pending[v] == 0)
                ready.push_back(v);
        for (std::size_t i = 0; i < ready.size(); ++i)
        {
            const VertexId v = ready[i];
            for_each_out(v, [&](EdgeId e) {
                if (!usable(e))
                    return;
                const VertexId to = edges_[e].to;
                level_[to] = std::max(level_[to], level_[v] + 1);
                if (--pending[to] == 0)
                    ready.push_back(to);
            });
        }
        std::uint32_t levels = 0;
        for (std::uint32_t l : level_)
            levels = std::max(levels, l + 1);
        make_csr(levels, vertices_.size(), [&](std::uint32_t v) { return level_[v]; }, level_offsets_, level_vertices_,
                 [](std::uint32_t) { return true; });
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

    std::vector<CornerBinding> bind_corners(const TimingGraph &graph,
                                            const std::vector<std::vector<const liberty::CompiledLibrary *>> &corners,
                                            util::MessageLog *messages)
    {
        const netlist::FlatNetlist &n = graph.netlist();
        std::vector<CornerBinding> out;
        for (std::size_t c = 0; c < corners.size(); ++c)
        {
            CornerBinding binding;
            binding.cells.reserve(n.instances().size());
            if (corners[c].empty())
            {
                for (const auto &instance : n.instances())
                {
                    binding.cells.push_back(instance.cell);
                    binding.libraries.push_back(instance.library >= 0 ? n.libraries().libraries()[instance.library].get() : nullptr);
                }
                for (const Edge &edge : graph.edges())
                    binding.edge_arcs.push_back(edge.arc);
                for (const CheckArc &check : graph.checks())
                    binding.check_arcs.push_back(check.arc);
                out.push_back(std::move(binding));
                continue;
            }
            // Each leaf's cell, by name, from the first library that has it.
            std::map<std::string, std::size_t, std::less<>> missing_cells;
            for (const auto &instance : n.instances())
            {
                const liberty::CompiledCell *cell = nullptr;
                const liberty::CompiledLibrary *from = nullptr;
                if (instance.cell)
                {
                    for (const liberty::CompiledLibrary *library : corners[c])
                        if ((cell = library->cell(instance.cell->name)))
                        {
                            from = library;
                            break;
                        }
                    if (!cell)
                        ++missing_cells[instance.cell->name];
                }
                binding.cells.push_back(cell);
                binding.libraries.push_back(from);
            }
            // Corner-0 arc -> this corner's, per (corner-0 cell, this cell).
            struct ArcMap
            {
                std::vector<int> arcs;
                std::vector<std::string> missing;
                std::size_t instances = 0;
            };
            std::map<std::pair<const liberty::CompiledCell *, const liberty::CompiledCell *>, ArcMap> maps;
            auto arc_map = [&](const liberty::CompiledCell *base, const liberty::CompiledCell *cell) -> ArcMap &
            {
                auto [it, made] = maps.try_emplace({base, cell});
                if (!made)
                    return it->second;
                auto pin_name = [](const liberty::CompiledCell &owner, int pin) { return pin >= 0 ? owner.pins[pin].name : std::string(); };
                using Key = std::tuple<std::string, std::string, le::LibertyTimingType, std::string, le::LibertyTimingSense>;
                // A check's timing_sense means nothing, and libraries differ on it.
                auto key = [&](const liberty::CompiledCell &owner, const liberty::CompiledArc &arc)
                {
                    return Key{pin_name(owner, arc.from_pin), pin_name(owner, arc.to_pin), arc.timing_type, arc.when,
                               is_check(arc.timing_type) ? le::LibertyTimingSense{} : arc.timing_sense};
                };
                std::map<Key, std::vector<int>> candidates;
                for (std::size_t a = 0; a < cell->arcs.size(); ++a)
                    candidates[key(*cell, cell->arcs[a])].push_back(static_cast<int>(a));
                std::map<Key, std::size_t> used;
                for (const liberty::CompiledArc &arc : base->arcs)
                {
                    const Key k = key(*base, arc);
                    const std::size_t nth = used[k]++;
                    auto found = candidates.find(k);
                    if (found != candidates.end() && nth < found->second.size())
                    {
                        it->second.arcs.push_back(found->second[nth]);
                        continue;
                    }
                    it->second.arcs.push_back(-1);
                    std::string text = std::format("{}->{} {}", std::get<0>(k), std::get<1>(k), le::to_string(arc.timing_type));
                    if (!arc.when.empty())
                        text += std::format(" when {}", arc.when);
                    it->second.missing.push_back(std::move(text));
                }
                return it->second;
            };
            for (netlist::Index i = 0; i < n.instances().size(); ++i)
                if (n.instances()[i].cell && binding.cells[i])
                    ++arc_map(n.instances()[i].cell, binding.cells[i]).instances;
            auto mapped = [&](netlist::Index instance, int arc)
            {
                const liberty::CompiledCell *cell = binding.cells[instance];
                if (arc < 0 || !cell)
                    return -1;
                return arc_map(n.instances()[instance].cell, cell).arcs[arc];
            };
            for (const Edge &edge : graph.edges())
                binding.edge_arcs.push_back(edge.kind == EdgeKind::cell ? mapped(n.pins()[graph.vertices()[edge.to].pin].instance, edge.arc) : -1);
            for (const CheckArc &check : graph.checks())
                binding.check_arcs.push_back(mapped(check.instance, check.arc));
            if (messages)
            {
                for (const auto &[name, count] : missing_cells)
                    messages->report("STA-GRF-003", util::Severity::warning,
                                     std::format("corner {}: no library has cell {} ({} instance{}); its arcs are disabled in this corner", c,
                                                 name, count, count == 1 ? "" : "s"));
                for (const auto &[cells, map] : maps)
                    for (const std::string &arc : map.missing)
                        messages->report("STA-GRF-004", util::Severity::warning,
                                         std::format("corner {}: cell {} has no arc {}; disabled on {} instance{} in this corner", c,
                                                     cells.second->name, arc, map.instances, map.instances == 1 ? "" : "s"));
            }
            out.push_back(std::move(binding));
        }
        return out;
    }
}
