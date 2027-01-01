#include "search/path_extents.hpp"

#include "search/path_use.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace sta::search
{
    namespace
    {
        using graph::EdgeId;
        using graph::VertexId;
        using netlist::Index;

        constexpr double never = std::numeric_limits<double>::infinity();
        constexpr int clock_use = static_cast<int>(PathUse::clock), data_use = static_cast<int>(PathUse::data);

        // In database units; nothing in it by default.
        struct Box
        {
            std::int32_t x0 = std::numeric_limits<std::int32_t>::max(), y0 = x0, x1 = std::numeric_limits<std::int32_t>::min(), y1 = x1;
            static Box of(const LeafPlace &p) { return p.known() ? Box{p.x, p.y, p.x, p.y} : Box{}; }
            bool empty() const { return x0 > x1; }
            void add(const Box &b)
            {
                x0 = std::min(x0, b.x0);
                y0 = std::min(y0, b.y0);
                x1 = std::max(x1, b.x1);
                y1 = std::max(y1, b.y1);
            }
            double diagonal() const { return empty() ? 0 : std::hypot(static_cast<double>(x1) - x0, static_cast<double>(y1) - y0); }
        };

        // From where paths start to a vertex, or from it to where they end.
        struct Reach
        {
            double depth = never; // never: no path
            Box box;
            void add(double d, const Box &b)
            {
                depth = std::min(depth, d);
                box.add(b);
            }
        };

        class Builder
        {
        public:
            Builder(const le::Root &root, const ExtentInputs &in, util::Executor *executor, PathExtents &out)
                : root_(root), in_(in), executor_(executor), out_(out), network_(in.network), graph_(network_.graph()), n_(graph_.netlist())
            {
            }

            void run()
            {
                locate();
                read_ports();
                out_.used.assign(n_.instances().size(), 0);
                before_.resize(graph_.vertices().size());
                after_.resize(graph_.vertices().size());
                for (const int use : {data_use, clock_use})
                {
                    if (use == clock_use)
                    {
                        std::ranges::fill(before_, Reach{});
                        std::ranges::fill(after_, Reach{});
                    }
                    const std::uint32_t levels = graph_.level_count();
                    for (std::uint32_t l = 0; l < levels; ++l)
                        each(graph_.level_vertices(l), [&](VertexId v) { before_[v] = use == data_use ? data_before(v) : clock_before(v); });
                    for (std::uint32_t l = levels; l-- > 0;)
                        each(graph_.level_vertices(l), [&](VertexId v) { after_[v] = use == data_use ? data_after(v) : clock_after(v); });
                    gather(use);
                }
                for (Index i = 0; i < out_.used.size(); ++i)
                    if (out_.used[i] && !out_.places[i].known())
                        if (out_.unplaced++ == 0)
                            out_.first_unplaced = i;
            }

        private:
            const le::Root &root_;
            const ExtentInputs &in_;
            util::Executor *executor_;
            PathExtents &out_;
            const ClockNetwork &network_;
            const graph::TimingGraph &graph_;
            const netlist::FlatNetlist &n_;
            std::vector<std::uint8_t> starts_, ends_; // by vertex
            std::vector<Reach> before_, after_;     // by vertex

            template <typename List, typename Fn>
            void each(const List &list, Fn fn) const
            {
                const auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t i = begin; i < end; ++i)
                        fn(list[i]);
                };
                if (executor_ && list.size() > 256)
                    executor_->parallel_for(list.size(), 256, body);
                else
                    body(0, list.size());
            }
            template <typename Fn>
            void each_index(std::size_t n, Fn fn) const
            {
                const auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t i = begin; i < end; ++i)
                        fn(static_cast<Index>(i));
                };
                if (executor_)
                    executor_->parallel_for(n, 1024, body);
                else
                    body(0, n);
            }

            void locate()
            {
                if (const auto ids = root_.get_technology_ids(); !ids.empty())
                    if (const auto *technology = root_.get_technology(ids.front()); technology && technology->database_units_microns > 0)
                        out_.unit = 1e-6 / technology->database_units_microns;
                out_.default_distance = in_.default_distance;
                out_.places.resize(n_.instances().size());
                each_index(out_.places.size(),
                           [&](Index i)
                           {
                               const le::PlacementData *placement = root_.get_placement(n_.instances()[i].placement);
                               if (!placement || !placement->location)
                                   return;
                               const auto fit = [](auto x)
                               { return static_cast<std::int32_t>(std::clamp<std::int64_t>(x, LeafPlace::none + std::int64_t{1}, std::numeric_limits<std::int32_t>::max())); };
                               out_.places[i] = {fit(placement->location->x), fit(placement->location->y)};
                           });
            }

            // Where input delays start paths and checks, output delays and gates end them.
            void read_ports()
            {
                starts_.assign(graph_.vertices().size(), 0);
                ends_.assign(graph_.vertices().size(), 0);
                const sdc::CompiledSdc &sdc = *network_.sdc_ptr();
                for (const sdc::CompiledConstraint *c : sdc.of(le::ChangeKlass::StaIoDelay))
                    if (const auto *d = root_.get_sta_io_delay(le::StaIoDelayId{c->index, c->generation}))
                        for (const Index pin : c->targets.pins)
                            (d->output ? ends_ : starts_)[graph_.vertex(pin, !d->output)] = 1;
                for (const sdc::CompiledConstraint *c : sdc.of(le::ChangeKlass::StaDataCheck))
                    if (c->points.size() == 2)
                        for (const Index pin : c->points[1].pins)
                            ends_[graph_.vertex(pin, false)] = 1;
                for (const graph::CheckArc &c : graph_.checks())
                    ends_[c.constrained] = 1;
                for (const ClockGate &gate : network_.gates())
                    ends_[gate.enable_pin] = 1;
            }

            Index leaf(VertexId v) const { return n_.pins()[graph_.vertices()[v].pin].instance; }
            Box place(VertexId v) const
            {
                const Index i = leaf(v);
                return i == netlist::none ? Box{} : Box::of(out_.places[i]);
            }

            double depth(EdgeId e) const { return arc_depth(graph_, in_.binding, e); }

            bool latch(EdgeId e) const { return graph_.edges()[e].latch_d_q && !network_.arcs_ptr()->disabled(e); }

            // Whether a clock goes on as a clock from `from` to `to`; `leaves`: whether
            // some clock there goes on as data instead.
            bool clock_goes_on(VertexId from, VertexId to, bool &leaves) const
            {
                bool on = false;
                for (const ClockNetwork::At &at : network_.at(from))
                {
                    const int next = network_.point(at.clock, to);
                    const bool path = next >= 0 && network_.points(at.clock)[static_cast<std::size_t>(next)].clock_path;
                    on |= path;
                    leaves |= !path;
                }
                return on;
            }

            Reach data_before(VertexId v) const
            {
                Reach out;
                if (network_.is_clock_source(v))
                {
                    // Only a clock that is nothing but data is any here.
                    for (const ClockNetwork::At &at : network_.at(v))
                        if (!network_.points(at.clock)[static_cast<std::size_t>(at.point)].clock_path)
                            out.depth = 0;
                }
                else
                {
                    bool any = false;
                    graph_.for_each_in(v,
                                       [&](EdgeId e)
                                       {
                                           const VertexId from = graph_.edges()[e].from;
                                           const ClockEdge kind = network_.edge_kind(e);
                                           any = true;
                                           if (kind == ClockEdge::sequential || latch(e))
                                               out.add(depth(e), place(from));
                                           else if (kind != ClockEdge::none)
                                           {
                                               if (before_[from].depth != never)
                                                   out.add(before_[from].depth + depth(e), before_[from].box);
                                               bool leaves = false;
                                               if (!network_.at(from).empty())
                                                   clock_goes_on(from, v, leaves);
                                               if (leaves || (kind == ClockEdge::preset_clear && !network_.at(from).empty()))
                                                   out.add(depth(e), place(from));
                                           }
                                       });
                    if (starts_[v] || (!any && graph_.vertices()[v].drives))
                        out.depth = 0;
                }
                if (out.depth != never)
                    out.box.add(place(v));
                return out;
            }

            Reach data_after(VertexId v) const
            {
                Reach out;
                if (ends_[v])
                    out.depth = 0;
                bool any = false;
                graph_.for_each_out(v,
                                    [&](EdgeId e)
                                    {
                                        any = true;
                                        const VertexId to = graph_.edges()[e].to;
                                        const ClockEdge kind = network_.edge_kind(e);
                                        if ((kind == ClockEdge::combinational || kind == ClockEdge::preset_clear) && !network_.is_clock_source(to) && after_[to].depth != never)
                                            out.add(after_[to].depth + depth(e), after_[to].box);
                                    });
                if (!any && n_.pins()[graph_.vertices()[v].pin].is_port())
                    out.depth = 0;
                if (out.depth != never)
                    out.box.add(place(v));
                return out;
            }

            Reach clock_before(VertexId v) const
            {
                Reach out;
                if (network_.at(v).empty())
                    return out;
                for (const ClockNetwork::At &at : network_.at(v))
                    if (const ClockPoint &p = network_.points(at.clock)[static_cast<std::size_t>(at.point)]; p.source || p.restart)
                        out.depth = 0;
                graph_.for_each_in(v,
                                   [&](EdgeId e)
                                   {
                                       const VertexId from = graph_.edges()[e].from;
                                       bool leaves = false;
                                       if (network_.edge_kind(e) == ClockEdge::combinational && before_[from].depth != never && clock_goes_on(from, v, leaves))
                                           out.add(before_[from].depth + depth(e), before_[from].box);
                                   });
                out.box.add(place(v));
                return out;
            }

            Reach clock_after(VertexId v) const
            {
                Reach out;
                if (network_.at(v).empty())
                    return out;
                for (const ClockNetwork::At &at : network_.at(v))
                    if (network_.points(at.clock)[static_cast<std::size_t>(at.point)].sink)
                        out.depth = 0;
                bool any = false;
                graph_.for_each_out(v,
                                    [&](EdgeId e)
                                    {
                                        if (network_.edge_kind(e) == ClockEdge::none)
                                            return;
                                        any = true;
                                        const VertexId to = graph_.edges()[e].to;
                                        bool leaves = false;
                                        if (network_.edge_kind(e) == ClockEdge::combinational && clock_goes_on(v, to, leaves) && after_[to].depth != never)
                                            out.add(after_[to].depth + depth(e), after_[to].box);
                                        else
                                            leaves = true;
                                        // It ends here for what branches off, or for a clock generated there.
                                        if (leaves)
                                            out.depth = 0;
                                    });
                if (!any)
                    out.depth = 0;
                out.box.add(place(v));
                return out;
            }

            // Each cell's and net's, from the ends of its edges.
            void gather(int use)
            {
                std::vector<Extent> &cells = out_.cells[use], &nets = out_.nets[use];
                cells.resize(n_.instances().size());
                each_index(cells.size(),
                           [&](Index i)
                           {
                               Reach all;
                               double own = never;
                               const netlist::FlatInstance &instance = n_.instances()[i];
                               for (Index pin = instance.first_pin; pin < instance.first_pin + instance.pin_count; ++pin)
                                   if (n_.pins()[pin].drives())
                                       graph_.for_each_in(graph_.vertex(pin, true),
                                                          [&](EdgeId e)
                                                          {
                                                              if (graph_.edges()[e].kind != graph::EdgeKind::cell)
                                                                  return;
                                                              own = std::min(own, depth(e));
                                                              if (through(e, use, all))
                                                                  out_.used[i] |= static_cast<std::uint8_t>(1U << use);
                                                          });
                               cells[i] = extent(all, own == never ? 1 : own);
                           });
                if (in_.nets)
                {
                    nets.resize(n_.nets().size());
                    each_index(nets.size(),
                               [&](Index i)
                               {
                                   Reach all;
                                   for (const Index pin : n_.nets()[i].pins)
                                       if (n_.pins()[pin].loads())
                                           graph_.for_each_in(graph_.vertex(pin, false), [&](EdgeId e) { through(e, use, all); });
                                   nets[i] = extent(all, 0);
                               });
                }
            }

            // Adds the paths through an edge; false for none.
            bool through(EdgeId e, int use, Reach &all) const
            {
                const graph::Edge &edge = graph_.edges()[e];
                const ClockEdge kind = network_.edge_kind(e);
                const bool starts = use == data_use && (kind == ClockEdge::sequential || latch(e));
                if (!starts && kind != ClockEdge::combinational && (kind != ClockEdge::preset_clear || use == clock_use))
                    return false;
                Reach from = before_[edge.from], to = after_[edge.to];
                bool leaves = false;
                const bool clock = !network_.at(edge.from).empty() && clock_goes_on(edge.from, edge.to, leaves);
                if (use == clock_use && !clock)
                    return false;
                // Data that starts at the edge.
                if (starts)
                    from = {};
                if (starts || (use == data_use && leaves))
                    from.add(0, place(edge.from));
                if (from.depth == never || to.depth == never)
                    return false;
                all.add(from.depth + depth(e) + to.depth, from.box);
                all.box.add(to.box);
                return true;
            }

            Extent extent(const Reach &all, double own) const
            {
                return {all.depth == never ? own : all.depth, all.box.empty() ? in_.default_distance : all.box.diagonal() * out_.unit};
            }
        };
    }

    double arc_depth(const graph::TimingGraph &graph, const graph::CornerBinding *const (&binding)[2], EdgeId e)
    {
        const graph::Edge &edge = graph.edges()[e];
        if (edge.kind == graph::EdgeKind::net)
            return 0;
        const Index leaf = graph.netlist().pins()[graph.vertices()[edge.to].pin].instance;
        double out = never;
        for (const graph::CornerBinding *b : binding)
            if (const le::liberty::CompiledCell *cell = b->cells[leaf]; cell && b->enabled(e))
                out = std::min(out, cell->arcs[static_cast<std::size_t>(b->edge_arc(e))].ocv_arc_depth);
        return out == never ? 1 : out;
    }

    double PathExtents::distance(std::span<const Index> leaves) const
    {
        Box all;
        for (const Index i : leaves)
            if (i != netlist::none)
                all.add(Box::of(places[i]));
        return all.empty() ? default_distance : all.diagonal() * unit;
    }

    PathExtents path_extents(const le::Root &root, const ExtentInputs &in, util::Executor *executor)
    {
        PathExtents out;
        Builder(root, in, executor, out).run();
        return out;
    }
}
