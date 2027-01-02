#include "delaycalc/delay_calc.hpp"

#include "delaycalc/edge_timing.hpp"
#include "delaycalc/rc_view.hpp"
#include "util/held_messages.hpp"
#include "util/reuse.hpp"
#include "util/same_bits.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace sta::delaycalc
{
    namespace
    {
        using netlist::Index;
        using graph::EdgeId;
        using graph::VertexId;

        bool applies(le::StaRiseFall rf, int r) { return rf == le::StaRiseFall::BOTH || (rf == le::StaRiseFall::RISE) == (r == rise); }
        bool applies(le::StaMinMax mm, int m) { return mm == le::StaMinMax::BOTH || (mm == le::StaMinMax::MAX) == (m == late); }

        bool is_combinational(le::LibertyTimingType type)
        {
            using T = le::LibertyTimingType;
            return type == T::COMBINATIONAL || type == T::COMBINATIONAL_RISE || type == T::COMBINATIONAL_FALL;
        }

        // Calls fn(constraint, data) for each constraint object of a class, in
        // sequence order (a later one overrides an earlier one's cases).
        template <typename Data, typename Get, typename Fn>
        void each(const sdc::CompiledSdc *sdc, le::ChangeKlass klass, Get get, Fn fn)
        {
            if (!sdc)
                return;
            for (const sdc::CompiledConstraint *c : sdc->of(klass))
                if (const Data *d = get(c->index, c->generation))
                    fn(*c, *d);
        }

        EdgeVariation no_variation()
        {
            EdgeVariation v;
            std::ranges::fill(std::span(&v.sigma[0][0][0], 8), no_value);
            return v;
        }

        // How an edge's delays vary, while it is worked out.
        struct Varied
        {
            EdgeVariation variation = no_variation();
            EdgeSkew skew = {};
            SlewVariation slew[2][2][2] = {}; // the output's
        };

        // The keys whose values differ, or that only one of the two has.
        template <typename Map, typename Fn>
        void each_difference(const Map &a, const Map &b, Fn fn)
        {
            for (const auto &[key, value] : a)
                if (const auto it = b.find(key); it == b.end() || !(it->second == value))
                    fn(key);
            for (const auto &[key, value] : b)
                if (!a.contains(key))
                    fn(key);
        }

        // Of two lists sorted by `key`, the keys whose items differ or that only one has.
        template <typename T, typename Key, typename Same, typename Fn>
        void each_difference(const std::vector<T> &a, const std::vector<T> &b, Key key, Same same, Fn fn)
        {
            for (std::size_t i = 0, j = 0; i < a.size() || j < b.size();)
                if (j == b.size() || (i < a.size() && std::invoke(key, a[i]) < std::invoke(key, b[j])))
                    fn(std::invoke(key, a[i++]));
                else if (i == a.size() || std::invoke(key, b[j]) < std::invoke(key, a[i]))
                    fn(std::invoke(key, b[j++]));
                else
                {
                    if (!same(a[i], b[j]))
                        fn(std::invoke(key, a[i]));
                    ++i, ++j;
                }
        }
    }

    class Calculator
    {
    public:
        Calculator(const le::Root &root, const Inputs &in, util::HeldMessages *messages, DelayCalc &out)
            : root_(root), in_(in), messages_(messages), out_(out), graph_(*in.graph), n_(graph_.netlist()), measure_(out.port_thresholds_)
        {
            out_.graph_ = in_.graph;
            for (int mm : {early, late})
                previous_crossings_[mm] = out_.binding_[mm] ? out_.binding_[mm]->crossings : nullptr;
            out_.binding_[early] = in_.binding[early];
            out_.binding_[late] = in_.binding[late];
            out_.library_owner_ = in_.library_owner;
            out_.options_ = in_.options;
            out_.port_thresholds_ = transition_measure(in_.options);
            out_.currents_ = in_.options.currents ? in_.currents : nullptr;
            out_.passes_ = in_.passes;
            out_.libraries_ = in_.libraries;
            previous_crosstalk_ = std::exchange(out_.crosstalk_, in_.crosstalk);
            previous_overrides_ = std::exchange(out_.overrides_, in_.overrides);
            for (int mm : {early, late})
                out_.rc_corner_[mm] = in_.rc_corner[mm];
        }

        Result<void> run(util::Executor *executor)
        {
            cache_thresholds();
            if (in_.options.statistical)
                out_.ratios_ = CellRatios(in_.options.variations, all_libraries());
            read_constraints(out_.read_);
            read_vertices(out_.clock_slews_, out_.starts_);
            compute_loads(executor);
            if (auto reduced = reduce_nets(executor); !reduced)
                return reduced;
            compute_drives();
            propagate(executor);
            count();
            if (auto varied = check_variation(); !varied)
                return varied;
            if (auto switched = check_crossings(); !switched)
                return switched;
            report();
            return {};
        }

        // Brings out_, the last result, up to date. False when that takes more
        // than `full_above` vertices: out_ is then good for nothing.
        // `swapped`: the leaves with another cell.
        Result<bool> update(std::span<const Index> rc_changed, const std::vector<Index> &swapped, std::size_t full_above, util::Executor *executor,
                            DelayChanges &changes)
        {
            if (swapped.size() > full_above)
                return false;
            const graph::GraphChanges &other = changes.graph;
            const auto vertices = static_cast<VertexId>(graph_.vertices().size());
            const auto leaves = static_cast<Index>(n_.instances().size());
            const auto net_count = static_cast<Index>(n_.nets().size());
            if (other.any())
            {
                if (vertices - std::min(vertices, other.vertices) + other.other_edges.size() > full_above)
                    return false;
                refit(other);
            }
            // Nets whose loads or wires may have changed.
            std::vector<Index> nets(rc_changed.begin(), rc_changed.end());
            nets.insert(nets.end(), other.other_nets.begin(), other.other_nets.end());
            for (Index k = other.nets; k < net_count; ++k)
                nets.push_back(k);
            DelayCalc::Constraints before = std::exchange(out_.read_, {});
            read_constraints(out_.read_);
            // (Of pins and nets that are others now, all is worked out anyway.)
            const auto net_of = [&](Index pin)
            {
                if (pin < other.pins)
                    if (const Index net = n_.pins()[pin].net; net != netlist::none)
                        nets.push_back(net);
            };
            const auto net = [&](Index k)
            {
                if (k < other.nets)
                    nets.push_back(k);
            };
            each_difference(before.port_loads, out_.read_.port_loads, net_of);
            each_difference(before.port_fanouts, out_.read_.port_fanouts, net_of);
            each_difference(before.net_loads, out_.read_.net_loads, net);
            each_difference(before.ideal, out_.read_.ideal, net);
            const auto each_pin = [&](Index leaf, auto fn)
            {
                const netlist::FlatInstance &instance = n_.instances()[leaf];
                for (Index pin = instance.first_pin; pin < instance.first_pin + instance.pin_count; ++pin)
                    fn(pin);
            };
            for (Index leaf : swapped)
                each_pin(leaf, net_of);
            // Loads that are elsewhere in their driver's swing.
            std::vector<EdgeId> crossed;
            for (int mm : {early, late})
                if (const auto &a = previous_crossings_[mm], &b = in_.binding[mm]->crossings; a != b)
                {
                    static const std::vector<graph::NetCrossing> none;
                    each_difference(a ? *a : none, b ? *b : none, &graph::NetCrossing::edge, std::equal_to(),
                                    [&](EdgeId e)
                                    {
                                        if (e < other.edges)
                                            crossed.push_back(e);
                                    });
                }
            for (EdgeId e : crossed)
                net_of(graph_.vertices()[graph_.edges()[e].to].pin);
            std::ranges::sort(nets);
            const auto repeated = std::ranges::unique(nets);
            nets.erase(repeated.begin(), repeated.end());

            changes.nets = nets;

            start_queue();
            // Latch D -> Q edges are no part of the levels.
            std::vector<EdgeId> latches;
            const auto driver_changed = [&](VertexId v)
            {
                queue(v);
                graph_.for_each_in(v,
                                   [&](EdgeId e)
                                   {
                                       if (graph_.edges()[e].latch_d_q)
                                           latches.push_back(e);
                                   });
            };

            for (Index leaf : swapped)
            {
                const bool thresholds = cache_thresholds(leaf);
                each_pin(leaf,
                         [&](Index pin)
                         {
                             each_vertex(pin,
                                         [&](VertexId v)
                                         {
                                             driver_changed(v);
                                             if (thresholds)
                                                 wires_changed(v, driver_changed);
                                         });
                         });
            }

            for (Index leaf = other.instances; leaf < leaves; ++leaf)
                cache_thresholds(leaf);
            for (VertexId v = other.vertices; v < vertices; ++v)
            {
                own_cap(v);
                driver_changed(v);
            }
            for (EdgeId e : other.other_edges)
                queue(graph_.edges()[e].to);
            for (EdgeId e : crossed)
                queue(graph_.edges()[e].to);
            for (Index pin : other.moved_pins)
                each_vertex(pin,
                            [&](VertexId v)
                            {
                                driver_changed(v);
                                if (graph_.vertices()[v].drives && out_.currents_)
                                    for_each_feeder(v, driver_changed);
                                // The network it drove isn't its own any more.
                                if (const std::uint32_t slot = out_.driver_reduced_[v]; slot != graph::none)
                                    out_.reduced_[slot] = {};
                            });

            std::vector<Reduction> work;
            for (Index k : nets)
            {
                const DelayCalc::NetLoad old = out_.nets_[k];
                net_load(k);
                const DelayCalc::NetLoad &now = out_.nets_[k];
                out_.stats_.nets_without_rc += without_rc(now);
                out_.stats_.nets_without_rc -= without_rc(old);
                const bool ideal = old.ideal != now.ideal || !util::same_bits(old.ideal_slew, now.ideal_slew);
                const bool load = ideal || !util::same_bits(old.total, now.total);
                for (Index pin : n_.nets()[k].pins)
                    each_vertex(pin,
                                [&](VertexId v)
                                {
                                    const graph::Vertex &vertex = graph_.vertices()[v];
                                    const DelayCalc::Slews own = out_.own_cap_[v];
                                    own_cap(v);
                                    const bool other_load = load || !util::same_bits(own.v, out_.own_cap_[v].v);
                                    // (Current sources see receivers' tables too: other pins may have the same capacitances.)
                                    if (ideal || (vertex.drives && (other_load || out_.currents_)))
                                        driver_changed(v);
                                    if (vertex.drives && other_load && out_.currents_)
                                        for_each_feeder(v, driver_changed);
                                    if (!vertex.drives)
                                        return;
                                    if (Reduction r = reduction(v, k); r.rc[early] || r.rc[late])
                                    {
                                        place(r);
                                        work.push_back(std::move(r));
                                    }
                                    else if (const std::uint32_t slot = out_.driver_reduced_[v]; slot != graph::none)
                                    {
                                        // The slot stays, for the next network here.
                                        if (std::ranges::any_of(std::span(&out_.reduced_[slot].resistive[0][0], 4), std::identity()))
                                            wires_changed(v, driver_changed);
                                        out_.reduced_[slot] = {};
                                    }
                                });
            }
            std::ranges::sort(work, {}, &Reduction::driver);
            if (work.size() > full_above)
                return false;
            std::vector<std::uint8_t> different(work.size(), 0);
            if (auto done = reduce_all(work, executor, &different); !done)
                return std::unexpected(done.error());
            for (std::size_t i = 0; i < work.size(); ++i)
                if (different[i])
                    wires_changed(work[i].driver, driver_changed);

            // The ports' drives, by the loads there.
            const auto drives = std::exchange(out_.drives_, {});
            const auto clock_drives = std::exchange(out_.clock_drives_, {});
            compute_drives();
            std::set<Index> ports;
            const auto port = [&](Index p) { ports.insert(p); };
            each_difference(drives, out_.drives_, &std::pair<Index, PortDrive>::first,
                            [](const auto &a, const auto &b) { return same_drive(a.second, b.second); }, port);
            if (!std::ranges::equal(clock_drives, out_.clock_drives_,
                                    [](const ClockDrive &a, const ClockDrive &b)
                                    { return a.port == b.port && a.clock == b.clock && a.clock_fall == b.clock_fall && same_drive(a.drive, b.drive); }))
                for (const auto &list : {std::span(clock_drives), std::span(std::as_const(out_.clock_drives_))})
                    for (const ClockDrive &d : list)
                        ports.insert(d.port);
            changes.ports.assign(ports.begin(), ports.end());
            each_difference(before.launches, out_.read_.launches, port);
            for (Index p : ports)
                queue(graph_.vertex(p, true));

            const auto clock_slews = std::exchange(out_.clock_slews_, {});
            const auto starts = std::exchange(out_.starts_, {});
            read_vertices(out_.clock_slews_, out_.starts_);
            const auto seed = [&](VertexId v)
            {
                if (v < other.vertices)
                    queue(v);
            };
            each_difference(clock_slews, out_.clock_slews_, &IdealSlew::vertex,
                            [](const IdealSlew &a, const IdealSlew &b) { return util::same_bits(a.transition, b.transition); }, seed);
            each_difference(starts, out_.starts_, std::identity(), std::equal_to(), seed);
            mark_vertices();
            if (previous_crosstalk_ != in_.crosstalk)
            {
                static const std::vector<CrosstalkDelta> none;
                each_difference(previous_crosstalk_ ? *previous_crosstalk_ : none, in_.crosstalk ? *in_.crosstalk : none, &CrosstalkDelta::edge,
                                [](const CrosstalkDelta &a, const CrosstalkDelta &b)
                                { return util::same_bits(a.delay, b.delay) && util::same_bits(a.slew, b.slew); },
                                [&](EdgeId e)
                                {
                                    if (e < other.edges)
                                        queue(graph_.edges()[e].to);
                                });
            }

            if (previous_overrides_ || in_.overrides)
            {
                static const Overrides none;
                const Overrides &a = previous_overrides_ ? *previous_overrides_ : none, &b = in_.overrides ? *in_.overrides : none;
                const auto same_given = [](const Overrides::Given &x, const Overrides::Given &y)
                { return util::same_bits(x.value, y.value) && util::same_bits(x.added, y.added); };
                each_difference(a.delays, b.delays, &Overrides::Given::id, same_given,
                                [&](EdgeId e)
                                {
                                    if (e >= other.edges)
                                        return;
                                    driver_changed(graph_.edges()[e].to);
                                    changes.edges.push_back(e); // its increment isn't in its EdgeTiming
                                });
                each_difference(a.checks, b.checks, &Overrides::Given::id, same_given,
                                [&](std::uint32_t c)
                                {
                                    if (c < other.checks)
                                        changes.slews.push_back(graph_.checks()[c].constrained);
                                });
                each_difference(a.transitions, b.transitions, &Overrides::Transition::vertex,
                                [](const Overrides::Transition &x, const Overrides::Transition &y) { return util::same_bits(x.value, y.value); }, seed);
            }

            if (!repropagate(full_above, latches, executor, changes))
                return false;
            std::ranges::sort(latches);
            const auto again = std::ranges::unique(latches);
            latches.erase(again.begin(), again.end());
            for (EdgeId e : latches)
                if (auto [timing, varied] = std::pair<EdgeTiming, Varied>{}; passes_of(e) && retime(e, timing, varied))
                    changes.edges.push_back(e);
            for (EdgeId e : changes.edges)
                mark_poor(e);
            if (auto varied = check_variation(); !varied)
                return std::unexpected(varied.error());
            if (auto switched = check_crossings(); !switched)
                return std::unexpected(switched.error());
            report();
            return true;
        }

    private:
        const le::Root &root_;
        const Inputs &in_;
        util::HeldMessages *messages_;
        DelayCalc &out_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        // SDC transitions are measured between the transition_*_pct options,
        // with no derate.
        const Thresholds &measure_;
        // Driving cells whose effective capacitance didn't settle.
        std::size_t unsettled_drives_ = 0;
        std::shared_ptr<const std::vector<CrosstalkDelta>> previous_crosstalk_; // of update()
        std::shared_ptr<const Overrides> previous_overrides_;
        std::shared_ptr<const std::vector<graph::NetCrossing>> previous_crossings_[2];

        static Thresholds transition_measure(const Options &options)
        {
            Thresholds t;
            for (int rf : {rise, fall})
            {
                t.lower[rf] = options.transition_lower;
                t.upper[rf] = options.transition_upper;
            }
            t.derive();
            return t;
        }

        using PortLoad = DelayCalc::PortLoad;
        using NetSetLoad = DelayCalc::NetSetLoad;
        using Launch = DelayCalc::Launch;

        // Each vertex's index into the ideal clock networks' slews, or none.
        std::vector<std::uint32_t> clock_slew_;
        std::vector<std::uint8_t> starts_;

        static bool same_drive(const PortDrive &a, const PortDrive &b)
        {
            return std::ranges::equal(std::span(&a.kind[0][0], 4), std::span(&b.kind[0][0], 4)) && util::same_bits(a.delay, b.delay) &&
                   util::same_bits(a.sigma, b.sigma) && util::same_bits(a.slew_sigma, b.slew_sigma) && util::same_bits(a.third, b.third) && util::same_bits(a.slew, b.slew);
        }

        // Those a cell of the design, or a driving cell, can be of.
        std::vector<const le::liberty::CompiledLibrary *> all_libraries() const
        {
            std::vector<const le::liberty::CompiledLibrary *> out = in_.libraries;
            if (in_.library_owner)
                for (const auto &library : in_.library_owner->libraries())
                    if (std::ranges::find(out, library.get()) == out.end())
                        out.push_back(library.get());
            return out;
        }

        // Makes room in out_ for what is new in the graph, as if nothing were
        // known there, and forgets what isn't in it any more.
        void refit(const graph::GraphChanges &other)
        {
            Stats &stats = out_.stats_;
            for (std::size_t k = other.nets; k < out_.nets_.size(); ++k)
                stats.nets_without_rc -= without_rc(out_.nets_[k]);
            for (std::size_t e = other.edges; e < out_.poor_.size(); ++e)
                count_poor(out_.poor_[e], false);
            const std::size_t vertices = graph_.vertices().size(), edges = graph_.edges().size(), nets = n_.nets().size();
            stats.nets = n_.live_nets();
            stats.edges = graph_.live_edges();
            // A net new here counts as one with RC before.
            DelayCalc::NetLoad fresh;
            fresh.rc[late] = true;
            graph::refit(out_.nets_, other.nets, nets, fresh);
            for (int mm : {early, late})
                graph::refit(out_.leaf_thresholds_[mm], other.instances, n_.instances().size());
            graph::refit(out_.driver_reduced_, other.vertices, vertices, graph::none);
            graph::refit(out_.edge_moments_, other.edges, edges, graph::none);
            for (EdgeId e : other.other_edges)
                out_.edge_moments_[e] = graph::none;
            graph::refit(out_.slews_, other.vertices, vertices);
            graph::refit(out_.own_cap_, other.vertices, vertices);
            graph::refit(out_.happens_, other.vertices, vertices, std::uint8_t(0b1111));
            graph::refit(out_.edges_, other.edges, edges);
            if (in_.options.statistical)
                graph::refit(out_.variation_, other.edges, edges, no_variation());
            if (in_.options.moments)
                graph::refit(out_.skew_, other.edges, edges);
            if (in_.options.transitions)
                graph::refit(out_.slew_spreads_, other.vertices, vertices);
            if (in_.options.transitions && in_.options.moments)
                graph::refit(out_.slew_skews_, other.vertices, vertices);
            graph::refit(out_.poor_, other.edges, edges);
            for (EdgeId e : other.gone_edges)
            {
                out_.edges_[e] = {};
                if (in_.options.statistical)
                    out_.variation_[e] = no_variation();
                if (in_.options.moments)
                    out_.skew_[e] = {};
                count_poor(std::exchange(out_.poor_[e], std::uint16_t(0)), false);
            }
            // (Those on a net get theirs with its load.)
            for (VertexId v : other.gone_vertices)
                own_cap(v);
        }

        // A pin's vertices: both sides of a bidirectional one.
        template <typename Fn>
        void each_vertex(Index pin, Fn fn) const
        {
            const VertexId load = graph_.vertex(pin, false), driver = graph_.vertex(pin, true);
            fn(load);
            if (driver != load)
                fn(driver);
        }

        // What drives the inputs of the cell with output `v`: a current source sees
        // receivers whose capacitance is by their output's load.
        template <typename Fn>
        void for_each_feeder(VertexId v, Fn fn) const
        {
            graph_.for_each_in(v,
                               [&](EdgeId through)
                               {
                                   if (graph_.edges()[through].kind == graph::EdgeKind::cell)
                                       graph_.for_each_in(graph_.edges()[through].from,
                                                          [&](EdgeId wire)
                                                          {
                                                              if (graph_.edges()[wire].kind == graph::EdgeKind::net)
                                                                  fn(graph_.edges()[wire].from);
                                                          });
                               });
        }

        // The vertices to work out again, by level.
        std::vector<std::vector<VertexId>> pending_;
        std::vector<std::uint8_t> queued_;
        void start_queue()
        {
            pending_.assign(graph_.level_count(), {});
            queued_.assign(graph_.vertices().size(), 0);
        }
        void queue(VertexId v)
        {
            if (std::exchange(queued_[v], std::uint8_t(1)) == 0)
                pending_[graph_.level(v)].push_back(v);
        }

        // What a driver sees of its net and what its loads get changed.
        template <typename Fn>
        void wires_changed(VertexId driver, Fn driver_changed)
        {
            driver_changed(driver);
            graph_.for_each_out(driver,
                                [&](EdgeId e)
                                {
                                    if (graph_.edges()[e].kind == graph::EdgeKind::net)
                                        queue(graph_.edges()[e].to);
                                });
        }

        void cache_thresholds()
        {
            for (int mm : {early, late})
                graph::fill(out_.leaf_thresholds_[mm], n_.instances().size());
            for (Index leaf = 0; leaf < n_.instances().size(); ++leaf)
                cache_thresholds(leaf);
        }
        // Whether they are another library's than before.
        bool cache_thresholds(Index leaf)
        {
            bool changed = false;
            for (int mm : {early, late})
            {
                // (A design's leaves are of few libraries.)
                const le::liberty::CompiledLibrary *library = in_.binding[mm]->libraries[leaf];
                auto &known = out_.threshold_libraries_;
                const auto at = static_cast<std::uint32_t>(std::ranges::find(known, library) - known.begin());
                if (at == known.size())
                {
                    known.push_back(library);
                    out_.library_thresholds_.push_back(Thresholds::of(library));
                }
                changed |= std::exchange(out_.leaf_thresholds_[mm][leaf], at) != at;
            }
            return changed;
        }

        double pin_cap(int mm, int rf, Index pin) const { return out_.pin_capacitance(pin, mm, rf); }

        void read_constraints(DelayCalc::Constraints &read)
        {
            auto &port_loads_ = read.port_loads;
            auto &net_loads_ = read.net_loads;
            auto &port_fanouts_ = read.port_fanouts;
            const sdc::CompiledSdc *sdc = in_.sdc.get();
            each<le::StaPortLoadData>(
                sdc, le::ChangeKlass::StaPortLoad, [&](auto i, auto g) { return root_.get_sta_port_load(le::StaPortLoadId{i, g}); },
                [&](const sdc::CompiledConstraint &c, const le::StaPortLoadData &d)
                {
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                        {
                            if (!applies(d.min_max, mm) || !applies(d.rf, rf))
                                continue;
                            for (Index pin : c.targets.pins)
                                (d.wire_load ? port_loads_[pin].wire : port_loads_[pin].pin)[mm][rf] = d.value;
                            for (Index net : c.targets.nets)
                            {
                                NetSetLoad &l = net_loads_[net];
                                l.value[mm][rf] = d.value;
                                l.set[mm][rf] = true;
                                l.subtract[mm][rf] = d.subtract_pin_load;
                            }
                        }
                });
            each<le::StaPortFanoutNumberData>(
                sdc, le::ChangeKlass::StaPortFanoutNumber,
                [&](auto i, auto g) { return root_.get_sta_port_fanout_number(le::StaPortFanoutNumberId{i, g}); },
                [&](const sdc::CompiledConstraint &c, const le::StaPortFanoutNumberData &d)
                {
                    for (Index pin : c.targets.pins)
                        port_fanouts_[pin] = d.value;
                });
            mark_ideal(read.ideal);
        }

        // Inputs' lists of vertices, in order.
        void read_vertices(std::vector<IdealSlew> &slews, std::vector<VertexId> &starts) const
        {
            slews = in_.clock_slews;
            std::ranges::stable_sort(slews, {}, &IdealSlew::vertex);
            // The last one of a vertex counts.
            const auto from = std::ranges::unique(slews.rbegin(), slews.rend(), {}, &IdealSlew::vertex);
            slews.erase(slews.begin(), from.begin().base());
            starts = in_.starts;
            std::ranges::sort(starts);
            const auto rest = std::ranges::unique(starts);
            starts.erase(rest.begin(), rest.end());
        }

        void compute_loads(util::Executor *executor)
        {
            const auto &nets = n_.nets();
            graph::fill(out_.nets_, nets.size(), {}, executor);
            auto body = [&](std::size_t begin, std::size_t end)
            {
                for (std::size_t k = begin; k < end; ++k)
                    net_load(static_cast<Index>(k));
            };
            if (executor)
                executor->parallel_for(nets.size(), 256, body);
            else
                body(0, nets.size());
            // Each driver's own pin capacitance, which its load leaves out.
            graph::fill(out_.own_cap_, graph_.vertices().size(), {}, executor);
            const auto own_caps = [&](std::size_t begin, std::size_t end)
            {
                for (std::size_t v = begin; v < end; ++v)
                    own_cap(static_cast<VertexId>(v));
            };
            if (executor)
                executor->parallel_for(graph_.vertices().size(), 4096, own_caps);
            else
                own_caps(0, graph_.vertices().size());
        }

        void own_cap(VertexId v)
        {
            const graph::Vertex &vertex = graph_.vertices()[v];
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    out_.own_cap_[v].v[mm][rf] = vertex.drives ? pin_cap(mm, rf, vertex.pin) : 0.0;
        }

        static bool without_rc(const DelayCalc::NetLoad &load) { return !load.rc[late] && !load.ideal; }

        void net_load(Index net)
        {
            const auto &port_loads_ = out_.read_.port_loads;
            const auto &net_loads_ = out_.read_.net_loads;
            const auto &port_fanouts_ = out_.read_.port_fanouts;
            const auto &nets = n_.nets();
            const std::size_t k = net;
            DelayCalc::NetLoad load;
            if (nets[k].deleted)
            {
                load.rc[late] = true; // not one without
                out_.nets_[k] = load;
                return;
            }
            for (int mm : {early, late})
            {
                double rc_wire = 0;
                if (in_.parasitics && in_.rc_corner[mm])
                    if (auto rc = in_.parasitics->find(net, *in_.rc_corner[mm]))
                    {
                        rc_wire = rc->total_capacitance(in_.options.coupling_factor);
                        load.rc[mm] = true;
                    }
                for (int rf : {rise, fall})
                {
                    double pins = 0, port_wire = 0;
                    for (Index pin : nets[k].pins)
                    {
                        pins += pin_cap(mm, rf, pin);
                        if (auto it = port_loads_.find(pin); it != port_loads_.end())
                            port_wire += it->second.wire[mm][rf];
                    }
                    double wire = rc_wire;
                    if (auto it = net_loads_.find(net); it != net_loads_.end() && it->second.set[mm][rf])
                    {
                        wire = it->second.value[mm][rf] - (it->second.subtract[mm][rf] ? pins : 0.0);
                        wire = std::max(wire, 0.0);
                        load.rc[mm] = true;
                    }
                    load.wire[mm][rf] = wire + port_wire;
                    load.total[mm][rf] = load.wire[mm][rf] + pins;
                }
            }
            for (Index pin : nets[k].pins)
            {
                const netlist::FlatPin &p = n_.pins()[pin];
                if (!p.loads())
                    continue;
                auto it = port_fanouts_.find(pin);
                load.fanout += p.is_port() && it != port_fanouts_.end() ? static_cast<std::uint32_t>(std::max(it->second, 0)) : 1;
            }
            if (const auto it = out_.read_.ideal.find(net); it != out_.read_.ideal.end())
            {
                load.ideal = it->second.ideal;
                std::ranges::copy(std::span(&it->second.slew[0][0], 4), &load.ideal_slew[0][0]);
            }
            out_.nets_[k] = load;
        }

        // set_ideal_network: the nets of its pins and ports, its nets, and
        // (without -no_propagate) every net reached from them through
        // combinational cells. set_ideal_transition on a pin of an ideal net
        // gives the net's slew.
        void mark_ideal(std::unordered_map<Index, DelayCalc::IdealNet> &nets)
        {
            const sdc::CompiledSdc *sdc = in_.sdc.get();
            std::vector<Index> work;
            auto mark = [&](Index net, bool propagate)
            {
                if (net == netlist::none || nets[net].ideal)
                    return;
                nets[net].ideal = true;
                if (propagate)
                    work.push_back(net);
            };
            each<le::StaIdealNetworkData>(
                sdc, le::ChangeKlass::StaIdealNetwork, [&](auto i, auto g) { return root_.get_sta_ideal_network(le::StaIdealNetworkId{i, g}); },
                [&](const sdc::CompiledConstraint &c, const le::StaIdealNetworkData &d)
                {
                    for (Index pin : c.targets.pins)
                        mark(n_.pins()[pin].net, !d.no_propagate);
                    for (Index net : c.targets.nets)
                        mark(net, !d.no_propagate);
                });
            while (!work.empty())
            {
                const Index net = work.back();
                work.pop_back();
                for (Index pin : n_.nets()[net].pins)
                {
                    if (!n_.pins()[pin].loads() || n_.pins()[pin].is_port())
                        continue;
                    graph_.for_each_out(graph_.vertex(pin),
                                        [&](EdgeId e)
                                        {
                                            const graph::Edge &edge = graph_.edges()[e];
                                            if (edge.kind != graph::EdgeKind::cell)
                                                return;
                                            const Index inst = n_.pins()[pin].instance;
                                            const le::liberty::CompiledCell *cell = n_.instances()[inst].shape;
                                            if (cell && edge.arc >= 0 && is_combinational(cell->arcs[edge.arc].timing_type))
                                                mark(n_.pins()[graph_.vertices()[edge.to].pin].net, true);
                                        });
                }
            }
            each<le::StaIdealTransitionData>(
                sdc, le::ChangeKlass::StaIdealTransition,
                [&](auto i, auto g) { return root_.get_sta_ideal_transition(le::StaIdealTransitionId{i, g}); },
                [&](const sdc::CompiledConstraint &c, const le::StaIdealTransitionData &d)
                {
                    for (Index pin : c.targets.pins)
                    {
                        const Index net = n_.pins()[pin].net;
                        if (net == netlist::none)
                            continue;
                        for (int mm : {early, late})
                            for (int rf : {rise, fall})
                                if (applies(d.min_max, mm) && applies(d.rf, rf))
                                    nets[net].slew[mm][rf] = measure_.to_canonical(d.value, rf);
                    }
                });
        }

        // One driver of a net with resistance: its network at the early and
        // late RC corners (null for none, or a lumped one).
        struct Reduction
        {
            VertexId driver = graph::none;
            Index net = netlist::none;
            std::shared_ptr<const parasitics::NetRc> rc[2];
        };

        // The networks with resistance that `v` drives; none on an ideal net.
        Reduction reduction(VertexId v, Index net) const
        {
            Reduction r{v, net, {}};
            if (in_.parasitics && !out_.nets_[net].ideal)
                for (int mm : {early, late})
                    if (in_.rc_corner[mm])
                        if (auto rc = in_.parasitics->find(net, *in_.rc_corner[mm]); rc && RcView::resistive(*rc))
                            r.rc[mm] = std::move(rc);
            return r;
        }

        // Gives a driver a place in reduced_ and its loads theirs, once.
        void place(const Reduction &r)
        {
            if (std::uint32_t &at = out_.driver_reduced_[r.driver]; at == graph::none)
            {
                at = static_cast<std::uint32_t>(out_.reduced_.size());
                out_.reduced_.emplace_back();
                if (out_.currents_)
                    out_.waves_.emplace_back();
            }
            graph_.for_each_out(r.driver,
                                [&](EdgeId e)
                                {
                                    if (graph_.edges()[e].kind != graph::EdgeKind::net || out_.edge_moments_[e] != graph::none)
                                        return;
                                    out_.edge_moments_[e] = static_cast<std::uint32_t>(out_.load_moments_.size());
                                    out_.load_moments_.emplace_back();
                                });
        }

        // Reduces every net with resistance, once per driver.
        Result<void> reduce_nets(util::Executor *executor)
        {
            graph::fill(out_.driver_reduced_, graph_.vertices().size(), graph::none);
            graph::fill(out_.edge_moments_, graph_.edges().size(), graph::none);
            if (!in_.parasitics)
                return {};
            const std::size_t vertices = graph_.vertices().size();
            constexpr std::size_t grain = 4096;
            std::vector<std::vector<Reduction>> parts(util::Executor::chunk_count(vertices, grain));
            const auto body = [&](std::size_t begin, std::size_t end)
            {
                for (std::size_t v = begin; v < end; ++v)
                {
                    const graph::Vertex &vertex = graph_.vertices()[v];
                    const Index net = n_.pins()[vertex.pin].net;
                    if (!vertex.drives || net == netlist::none)
                        continue;
                    if (Reduction r = reduction(static_cast<VertexId>(v), net); r.rc[early] || r.rc[late])
                        parts[v / grain].push_back(std::move(r));
                }
            };
            if (executor)
                executor->parallel_for(vertices, grain, body);
            else
                body(0, vertices);
            std::vector<Reduction> work;
            std::size_t drivers = 0;
            for (const std::vector<Reduction> &part : parts)
                drivers += part.size();
            work.reserve(drivers);
            for (std::vector<Reduction> &part : parts)
                std::ranges::move(part, std::back_inserter(work));
            // At the most: a load with two drivers counts for each.
            std::size_t loads = 0;
            for (const Reduction &r : work)
                loads += n_.nets()[r.net].pins.size() - 1;
            graph::make_room(out_.reduced_, drivers, executor);
            graph::make_room(out_.load_moments_, loads, executor);
            if (out_.currents_)
                graph::make_room(out_.waves_, drivers, executor);
            for (const Reduction &r : work)
                place(r);
            return reduce_all(work, executor, nullptr);
        }

        // `different`: which of them the driver or a load sees another wire of.
        Result<void> reduce_all(const std::vector<Reduction> &work, util::Executor *executor, std::vector<std::uint8_t> *different)
        {
            std::vector<std::optional<Error>> errors(work.size());
            auto body = [&](std::size_t begin, std::size_t end)
            {
                for (std::size_t i = begin; i < end; ++i)
                {
                    DelayCalc::Reduced &reduced = out_.reduced_[out_.driver_reduced_[work[i].driver]];
                    const DelayCalc::Reduced old = std::exchange(reduced, {});
                    std::vector<DelayCalc::LoadMoments> loads;
                    if (different)
                        for_each_load(work[i].driver, [&](EdgeId e, auto &) { loads.push_back(out_.load_moments_[out_.edge_moments_[e]]); });
                    if (auto done = reduce(work[i], reduced); !done)
                        errors[i] = std::move(done.error());
                    if (!different)
                        continue;
                    bool same = true;
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                        {
                            const parasitics::PiModel &a = old.pi[mm][rf], &b = reduced.pi[mm][rf];
                            same = same && old.resistive[mm][rf] == reduced.resistive[mm][rf] && util::same_bits(a.c_near, b.c_near) && util::same_bits(a.r, b.r) &&
                                   util::same_bits(a.c_far, b.c_far);
                        }
                    std::size_t k = 0;
                    for_each_load(work[i].driver,
                                  [&](EdgeId, WireMoments(&at)[2][2])
                                  {
                                      for (int mm : {early, late})
                                          for (int rf : {rise, fall})
                                          {
                                              const WireMoments &a = loads[k].at[mm][rf], &b = at[mm][rf];
                                              same = same && util::same_bits(a.m1, b.m1) && util::same_bits(a.m2, b.m2) && util::same_bits(a.m3, b.m3);
                                          }
                                      ++k;
                                  });
                    (*different)[i] = !same;
                }
            };
            if (executor)
                executor->parallel_for(work.size(), 64, body);
            else
                body(0, work.size());
            const auto first = std::ranges::find_if(errors, [](const auto &e) { return e.has_value(); });
            if (first == errors.end())
                return {};
            std::set<Index> nets;
            for (std::size_t i = 0; i < work.size(); ++i)
                if (errors[i])
                    nets.insert(work[i].net);
            return fail((*first)->id, nets.size() == 1 ? (*first)->text
                                                       : std::format("{} (and {} more net(s) with RC that can't be timed)", (*first)->text,
                                                                     nets.size() - 1));
        }

        Result<void> reduce(const Reduction &r, DelayCalc::Reduced &out)
        {
            const auto &port_loads_ = out_.read_.port_loads;
            const auto &net_loads_ = out_.read_.net_loads;
            const Index driver = graph_.vertices()[r.driver].pin;
            // Cases with the same network and capacitances share a solution.
            struct Solved
            {
                const parasitics::NetRc *rc;
                int mm, rf;
                std::vector<double> caps;
            };
            std::vector<Solved> solved;
            for (int mm : {early, late})
            {
                if (!r.rc[mm])
                    continue;
                const RcView network{*r.rc[mm], driver};
                const auto describe = [&]
                {
                    const le::NetParasiticsData *data = root_.get_net_parasitics(r.rc[mm]->id);
                    return std::format("the RC of net {} ({})", n_.nets()[r.net].name, data ? data->source : "");
                };
                const std::vector<double> wire = network.wire_caps(in_.options.coupling_factor);
                for (int rf : {rise, fall})
                {
                    if (auto it = net_loads_.find(r.net); it != net_loads_.end() && it->second.set[mm][rf])
                        continue; // set_load is the wire
                    std::vector<double> caps = wire;
                    for (Index pin : n_.nets()[r.net].pins)
                    {
                        const auto node = network.node(pin);
                        if (!node)
                            return fail("STA-DLY-006", std::format("{} has no node for {}", describe(), n_.pin_name(pin)));
                        if (pin != driver)
                            caps[*node] += pin_cap(mm, rf, pin);
                        if (auto it = port_loads_.find(pin); it != port_loads_.end())
                            caps[*node] += it->second.wire[mm][rf];
                    }
                    out.resistive[mm][rf] = true;
                    const auto same = std::ranges::find_if(solved, [&](const Solved &s) { return s.rc == r.rc[mm].get() && s.caps == caps; });
                    if (same != solved.end())
                    {
                        out.pi[mm][rf] = out.pi[same->mm][same->rf];
                        for_each_load(r.driver, [&](EdgeId, WireMoments(&at)[2][2]) { at[mm][rf] = at[same->mm][same->rf]; });
                        continue;
                    }
                    auto moments = network.moments(*network.node(driver), caps);
                    if (!moments)
                        return fail(moments.error().id, std::format("{}: {}", describe(), moments.error().text));
                    for (Index pin : n_.nets()[r.net].pins)
                        if (!moments->connected[*network.node(pin)])
                            return fail("STA-DLY-006",
                                        std::format("{} doesn't connect {} to {}", describe(), n_.pin_name(driver), n_.pin_name(pin)));
                    out.pi[mm][rf] = parasitics::pi_model(parasitics::admittance(*moments, caps));
                    for_each_load(r.driver,
                                  [&](EdgeId e, WireMoments(&at)[2][2])
                                  {
                                      const std::uint32_t k = *network.node(graph_.vertices()[graph_.edges()[e].to].pin);
                                      at[mm][rf] = {moments->m1[k], moments->m2[k], moments->m3[k]};
                                  });
                    solved.push_back({r.rc[mm].get(), mm, rf, std::move(caps)});
                }
            }
            return {};
        }

        // Calls fn(edge, its moments) for each load of a reduced driver.
        template <typename Fn>
        void for_each_load(VertexId driver, Fn fn)
        {
            graph_.for_each_out(driver,
                                [&](EdgeId e)
                                {
                                    if (graph_.edges()[e].kind == graph::EdgeKind::net)
                                        fn(e, out_.load_moments_[out_.edge_moments_[e]].at);
                                });
        }

        // The worst result of a driving cell's arcs into its output pin, at
        // the port's load, for each output transition.
        bool driving_cell(le::StaDrivingCellId id, const le::StaDrivingCellData &d, Index port, PortDrive &drive, int mm, int rf)
        {
            const std::optional<DrivingPin> found = driving_pin(d, in_.libraries);
            if (!found)
                return false;
            double sigma = 0, slew_sigma = 0, third = no_value;
            const DrivingCellTiming t = driving_cell_timing(
                out_, d, *found, graph_.vertex(port, true), mm, rf,
                [&](const le::liberty::CompiledArc &arc, const Thresholds &th, int in_rf, double input, const LoadedArcDelay &r)
                {
                    if (!in_.options.statistical)
                        return 0.0;
                    const Variation v = arc_variation(arc, th, mm, in_rf, rf, input, r, out_.ratios_.of(found->cell), in_.options.moments, in_.options.transitions);
                    if (v.sigma > sigma)
                        sigma = v.sigma;
                    slew_sigma = std::max(slew_sigma, v.slew_sigma);
                    merge(third, v.third, mm);
                    return v.shift;
                });
            unsettled_drives_ += t.unsettled;
            if (t.delay != t.delay)
                return false;
            drive.kind[mm][rf] = DriveKind::driving_cell;
            drive.cell[mm][rf] = id;
            drive.delay[mm][rf] = t.delay;
            drive.sigma[mm][rf] = sigma;
            drive.slew_sigma[mm][rf] = slew_sigma;
            drive.third[mm][rf] = third == third ? third : 0;
            drive.slew[mm][rf] = t.slew;
            return true;
        }

        PortDrive &clock_drive(Index port, const std::string &clock, bool clock_fall)
        {
            for (ClockDrive &d : out_.clock_drives_)
                if (d.port == port && d.clock == clock && d.clock_fall == clock_fall)
                    return d.drive;
            out_.clock_drives_.push_back({port, clock, clock_fall, {}});
            return out_.clock_drives_.back().drive;
        }

        void read_launches(const sdc::CompiledSdc &sdc)
        {
            auto &launches_ = out_.read_.launches;
            for (const ClockDrive &d : out_.clock_drives_)
                launches_[d.port];
            auto add = [&](Index port, Launch launch)
            {
                if (auto it = launches_.find(port); it != launches_.end())
                    it->second.insert(std::move(launch));
            };
            each<le::StaIoDelayData>(
                &sdc, le::ChangeKlass::StaIoDelay, [&](auto i, auto g) { return root_.get_sta_io_delay(le::StaIoDelayId{i, g}); },
                [&](const sdc::CompiledConstraint &c, const le::StaIoDelayData &d)
                {
                    if (!d.output)
                        for (Index pin : c.targets.pins)
                            add(pin, {d.clock, d.clock_fall});
                });
            for (const sdc::CompiledClock &clock : sdc.clocks())
                for (Index pin : clock.sources)
                    for (bool clock_fall : {false, true})
                        add(pin, {clock.name, clock_fall});
        }

        void compute_drives()
        {
            const sdc::CompiledSdc *sdc = in_.sdc.get();
            if (!sdc)
                return;
            // The three commands override each other: the latest wins per case.
            struct Setting
            {
                int sequence;
                const sdc::CompiledConstraint *c;
                le::ChangeKlass klass;
            };
            std::vector<Setting> settings;
            for (le::ChangeKlass k : {le::ChangeKlass::StaDrivingCell, le::ChangeKlass::StaDrive, le::ChangeKlass::StaInputTransition})
                for (const sdc::CompiledConstraint *c : sdc->of(k))
                    settings.push_back({c->sequence, c, k});
            std::ranges::stable_sort(settings, {}, &Setting::sequence);
            std::unordered_map<Index, PortDrive> drives;
            std::size_t unusable = 0;
            std::string first;
            for (const Setting &s : settings)
            {
                const auto &c = *s.c;
                for (Index port : c.targets.pins)
                {
                    const netlist::FlatPin &p = n_.pins()[port];
                    if (!p.is_port() || !p.drives() || p.net == netlist::none)
                        continue;
                    if (s.klass == le::ChangeKlass::StaDrivingCell)
                    {
                        const le::StaDrivingCellData *d = root_.get_sta_driving_cell(le::StaDrivingCellId{c.index, c.generation});
                        if (!d)
                            continue;
                        PortDrive *drive = d->clock.empty() ? &drives[port] : &clock_drive(port, d->clock, d->clock_fall);
                        for (int mm : {early, late})
                            for (int rf : {rise, fall})
                                if (applies(d->min_max, mm) && applies(d->rf, rf) && !driving_cell(le::StaDrivingCellId{c.index, c.generation}, *d, port, *drive, mm, rf))
                                {
                                    if (unusable++ == 0)
                                        first = std::format("{} on {}", d->lib_cell, p.name);
                                }
                    }
                    else if (s.klass == le::ChangeKlass::StaDrive)
                    {
                        const le::StaDriveData *d = root_.get_sta_drive(le::StaDriveId{c.index, c.generation});
                        if (!d)
                            continue;
                        for (int mm : {early, late})
                            for (int rf : {rise, fall})
                            {
                                if (!applies(d->min_max, mm) || !applies(d->rf, rf))
                                    continue;
                                const double load = out_.load(graph_.vertex(port, true), mm, rf);
                                const double l = measure_.lower[rf], h = measure_.upper[rf];
                                PortDrive &drive = drives[port];
                                drive.kind[mm][rf] = DriveKind::resistance;
                                drive.delay[mm][rf] = d->value * load;
                                drive.sigma[mm][rf] = drive.slew_sigma[mm][rf] = drive.third[mm][rf] = 0;
                                drive.slew[mm][rf] = d->value * load * std::log((1 - l) / (1 - h)) / (h - l);
                            }
                    }
                    else
                    {
                        const le::StaInputTransitionData *d = root_.get_sta_input_transition(le::StaInputTransitionId{c.index, c.generation});
                        if (!d)
                            continue;
                        PortDrive &drive = d->clock.empty() ? drives[port] : clock_drive(port, d->clock, d->clock_fall);
                        for (int mm : {early, late})
                            for (int rf : {rise, fall})
                                if (applies(d->min_max, mm) && applies(d->rf, rf))
                                {
                                    drive.kind[mm][rf] = DriveKind::input_transition;
                                    drive.delay[mm][rf] = 0;
                                    drive.sigma[mm][rf] = drive.slew_sigma[mm][rf] = drive.third[mm][rf] = 0;
                                    drive.slew[mm][rf] = measure_.to_canonical(d->value, rf);
                                }
                    }
                }
            }
            out_.drives_.assign(drives.begin(), drives.end());
            std::ranges::sort(out_.drives_, {}, &std::pair<Index, PortDrive>::first);
            if (!out_.clock_drives_.empty())
                read_launches(*sdc);
            if (unusable && messages_)
                messages_->report("STA-DLY-005", util::Severity::warning,
                                  std::format("{} set_driving_cell case(s) can't be used (no such cell, output pin or arc), first {}; "
                                              "those ports are driven ideally",
                                              unusable, first));
        }

        std::uint8_t passes_of(EdgeId e) const { return in_.passes ? (*in_.passes)[e] : std::uint8_t(0b1111); }

        // Works an edge out again; whether it changed. `timing` and `varied`, which comes empty,
        // get what it is now.
        bool retime(EdgeId e, EdgeTiming &timing, Varied &varied, EdgeWaves *waves = nullptr)
        {
            timing = edge_timing(e, varied, waves);
            PackedTiming now(timing);
            const bool same_variation = (out_.variation_.empty() || util::same_bits(varied.variation.sigma, out_.variation_[e].sigma)) &&
                                        (out_.skew_.empty() || util::same_bits(varied.skew.third, out_.skew_[e].third));
            if (same_variation && now.same(out_.edges_[e]))
                return false;
            out_.edges_[e] = std::move(now);
            if (!same_variation)
                keep(e, varied);
            return true;
        }

        void keep(EdgeId e, const Varied &varied)
        {
            if (!out_.variation_.empty())
                out_.variation_[e] = varied.variation;
            if (!out_.skew_.empty())
                out_.skew_[e] = varied.skew;
        }

        // Works an edge out for the first time. `varied` comes empty.
        EdgeTiming time(EdgeId e, Varied &varied, EdgeWaves *waves = nullptr)
        {
            const EdgeTiming out = edge_timing(e, varied, waves);
            out_.edges_[e] = out;
            keep(e, varied);
            return out;
        }

        // `varied`, which comes empty, gets the variation with statistical timing.
        EdgeTiming edge_timing(EdgeId e, Varied &varied, EdgeWaves *waves) const
        {
            const CellRatios::Ratios *ratios[2] = {};
            if (in_.options.statistical && graph_.edges()[e].kind == graph::EdgeKind::cell)
                for (int mm : {early, late})
                    ratios[mm] = out_.ratios_.of(in_.binding[mm]->library_cell(n_.pins()[graph_.vertices()[graph_.edges()[e].from].pin].instance));
            const bool transitions = in_.options.transitions;
            const VertexId from = graph_.edges()[e].from;
            const auto vary = [&](const le::liberty::CompiledArc &arc, const Thresholds &th, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay &r)
            {
                if (transitions)
                {
                    const Variation own = arc_variation(arc, th, mm, in_rf, out_rf, slew, r, ratios[mm], in_.options.moments, true);
                    const SlewVariation in = out_.slew_variation(from, mm, in_rf);
                    const CarriedVariation v = carried(own, in, out_.slew_slopes(e, mm, in_rf, out_rf, slew, &r, in));
                    varied.variation.sigma[mm][in_rf][out_rf] = own.sigma == own.sigma ? v.delay.sigma : v.delay.sigma > 0 ? -v.delay.sigma : no_value;
                    varied.skew.third[mm][in_rf][out_rf] = v.delay.third;
                    varied.slew[mm][in_rf][out_rf] = v.slew;
                    return own.shift;
                }
                const Variation v = arc_variation(arc, th, mm, in_rf, out_rf, slew, r, ratios[mm], in_.options.moments);
                varied.variation.sigma[mm][in_rf][out_rf] = v.sigma;
                varied.skew.third[mm][in_rf][out_rf] = v.third;
                return v.shift;
            };
            const EdgeTiming t = delaycalc::edge_timing(out_, e, passes_of(e), in_.options.statistical ? &vary : nullptr, waves);
            if (transitions && graph_.edges()[e].kind == graph::EdgeKind::net)
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        if (const SlewVariation in = out_.slew_variation(from, mm, rf); in.any() && t.has(mm, rf, rf))
                        {
                            const CarriedVariation v = out_.carried_case(e, mm, rf, rf, out_.slew(from, mm, rf), nullptr, in);
                            varied.variation.sigma[mm][rf][rf] = v.delay.sigma > 0 ? -v.delay.sigma : no_value;
                            varied.skew.third[mm][rf][rf] = v.delay.third;
                            varied.slew[mm][rf][rf] = v.slew;
                        }
            return t;
        }

        // `changed`: gets the edges into `v` whose timing changed.
        void vertex(VertexId v, std::vector<EdgeId> *changed = nullptr)
        {
            std::vector<std::uint8_t> &happens_ = out_.happens_;
            DelayCalc::Slews &s = out_.slews_[v];
            for (auto &mm : s.v)
                for (double &x : mm)
                    x = no_value;
            // From transitions that don't happen: used only for want of others.
            DelayCalc::Slews unlikely = s;
            bool fed = false;
            // How the slews vary, from transitions that don't happen ([0]) and that do.
            std::optional<SlewVariation> spreads[2][2][2];
            WaveChoice choice;
            // Only what a wire with resistance changes is worth a waveform.
            const bool waves = out_.currents_ && out_.driver_reduced_[v] != graph::none;
            EdgeWaves of_edge;
            graph_.for_each_in(v,
                               [&](EdgeId e)
                               {
                                   const graph::Edge &edge = graph_.edges()[e];
                                   if (edge.latch_d_q || !graph_.is_delay_edge(e) || !passes_of(e))
                                       return;
                                   fed = true;
                                   if (waves)
                                       of_edge = {};
                                   EdgeTiming t;
                                   Varied varied;
                                   if (!changed)
                                       t = time(e, varied, waves ? &of_edge : nullptr);
                                   else if (retime(e, t, varied, waves ? &of_edge : nullptr))
                                       changed->push_back(e);
                                   if (in_.options.transitions)
                                       for (int mm : {early, late})
                                           for (int i : {rise, fall})
                                               for (int o : {rise, fall})
                                                   if (t.slew[mm][i][o] == t.slew[mm][i][o])
                                                   {
                                                       auto &into = spreads[happens_[edge.from] >> (2 * mm + i) & 1][mm][o];
                                                       into = into ? worst(*into, varied.slew[mm][i][o], mm) : varied.slew[mm][i][o];
                                                   }
                                   for (int mm : {early, late})
                                       for (int i : {rise, fall})
                                           for (int o : {rise, fall})
                                               merge((happens_[edge.from] >> (2 * mm + i) & 1 ? s : unlikely).v[mm][o], t.slew[mm][i][o], mm);
                                   if (waves)
                                       choice.add(t, of_edge, happens_[edge.from]);
                               });
            std::uint8_t happens = 0;
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    if (s.v[mm][rf] == s.v[mm][rf])
                        happens |= static_cast<std::uint8_t>(1u << (2 * mm + rf));
                    else
                        s.v[mm][rf] = unlikely.v[mm][rf];
            // A startpoint makes both transitions.
            happens_[v] = fed && !starts_[v] ? happens : std::uint8_t(0b1111);
            const graph::Vertex &vx = graph_.vertices()[v];
            const netlist::FlatPin &pin = n_.pins()[vx.pin];
            if (pin.is_port() && vx.drives)
                out_.port_slew(vx.pin, s.v);
            if (pin.net != netlist::none && out_.nets_[pin.net].ideal)
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        s.v[mm][rf] = out_.nets_[pin.net].ideal_slew[mm][rf];
            if (const std::uint32_t i = clock_slew_[v]; i != graph::none)
            {
                const bool ideal_net = pin.net != netlist::none && out_.nets_[pin.net].ideal;
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        if (const double t = out_.clock_slews_[i].transition[mm][rf]; t == t)
                            s.v[mm][rf] = measure_.to_canonical(t, rf);
                        else if (!ideal_net)
                            s.v[mm][rf] = 0;
            }
            for (auto &mm : s.v)
                for (double &x : mm)
                    if (x != x)
                        x = 0;
            if (out_.overrides_)
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        if (const double t = out_.overrides_->transition(v, mm, rf); t == t)
                            s.v[mm][rf] = measure_.to_canonical(t, rf);
            if (in_.options.transitions)
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                    {
                        const double given = out_.overrides_ ? out_.overrides_->transition(v, mm, rf) : no_value;
                        const bool exact = given == given || clock_slew_[v] != graph::none || (pin.net != netlist::none && out_.nets_[pin.net].ideal);
                        const SlewVariation of = exact                          ? SlewVariation{}
                                                 : pin.is_port() && vx.drives ? out_.port_slew_variation(vx.pin, mm, rf)
                                                                              : spreads[happens >> (2 * mm + rf) & 1][mm][rf].value_or(SlewVariation{});
                        out_.slew_spreads_[v].variance[mm][rf] = of.variance;
                        out_.slew_spreads_[v].common[mm][rf] = of.common;
                        if (!out_.slew_skews_.empty())
                        {
                            DelayCalc::SlewSkew &skew = out_.slew_skews_[v];
                            skew.third[mm][rf] = of.third;
                            skew.slews[mm][rf] = of.slews;
                            skew.arrivals[mm][rf] = of.arrivals;
                        }
                    }
            if (waves)
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        out_.waves_[out_.driver_reduced_[v]].of[mm][rf] = choice.of(s.v[mm][rf], mm, rf);
        }

        void mark_vertices()
        {
            const std::size_t vertices = graph_.vertices().size();
            starts_.assign(vertices, 0);
            for (VertexId v : out_.starts_)
                starts_[v] = 1;
            clock_slew_.assign(vertices, graph::none);
            for (std::size_t i = 0; i < out_.clock_slews_.size(); ++i)
                clock_slew_[out_.clock_slews_[i].vertex] = static_cast<std::uint32_t>(i);
        }

        // Works the queued vertices out, and those after them while something
        // changes. False when they are more than `full_above`.
        bool repropagate(std::size_t full_above, std::vector<EdgeId> &latches, util::Executor *executor, DelayChanges &changes)
        {
            constexpr std::size_t grain = 64;
            for (std::uint32_t level = 0; level < graph_.level_count(); ++level)
            {
                const std::vector<VertexId> vs = std::move(pending_[level]);
                if (vs.empty())
                    continue;
                if ((changes.vertices += vs.size()) > full_above)
                    return false;
                struct Part
                {
                    std::vector<EdgeId> edges;
                    std::vector<VertexId> slews, others; // others: only their happens_, waveforms or variation did
                };
                std::vector<Part> parts(util::Executor::chunk_count(vs.size(), grain));
                auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t i = begin; i < end; ++i)
                    {
                        const VertexId v = vs[i];
                        const DelayCalc::Slews slews = out_.slews_[v];
                        const std::uint8_t happens = out_.happens_[v];
                        const DelayCalc::Waves *waves = out_.currents_ && out_.driver_reduced_[v] != graph::none ? &out_.waves_[out_.driver_reduced_[v]] : nullptr;
                        const DelayCalc::Waves old_waves = waves ? *waves : DelayCalc::Waves{};
                        const DelayCalc::SlewSpread spread = in_.options.transitions ? out_.slew_spreads_[v] : DelayCalc::SlewSpread{};
                        const DelayCalc::SlewSkew skew = out_.slew_skews_.empty() ? DelayCalc::SlewSkew{} : out_.slew_skews_[v];
                        const auto varies_otherwise = [&]
                        {
                            return (in_.options.transitions && !(util::same_bits(spread.variance, out_.slew_spreads_[v].variance) && util::same_bits(spread.common, out_.slew_spreads_[v].common))) ||
                                   (!out_.slew_skews_.empty() && !(util::same_bits(skew.third, out_.slew_skews_[v].third) && util::same_bits(skew.slews, out_.slew_skews_[v].slews) &&
                                                                   util::same_bits(skew.arrivals, out_.slew_skews_[v].arrivals)));
                        };
                        Part &part = parts[i / grain];
                        vertex(v, &part.edges);
                        if (!util::same_bits(slews.v, out_.slews_[v].v))
                            part.slews.push_back(v);
                        else if (happens != out_.happens_[v] || (waves && !(old_waves == *waves)) || varies_otherwise())
                            part.others.push_back(v);
                    }
                };
                if (executor && vs.size() > grain)
                    executor->parallel_for(vs.size(), grain, body);
                else
                    body(0, vs.size());
                for (const Part &part : parts)
                {
                    changes.edges.insert(changes.edges.end(), part.edges.begin(), part.edges.end());
                    changes.slews.insert(changes.slews.end(), part.slews.begin(), part.slews.end());
                    for (const auto *list : {&part.slews, &part.others})
                        for (VertexId v : *list)
                            graph_.for_each_out(v,
                                                [&](EdgeId e)
                                                {
                                                    if (graph_.edges()[e].latch_d_q)
                                                        latches.push_back(e);
                                                    else if (graph_.is_delay_edge(e) && passes_of(e))
                                                        queue(graph_.edges()[e].to);
                                                });
                }
            }
            return true;
        }

        void propagate(util::Executor *executor)
        {
            const std::size_t vertices = graph_.vertices().size();
            graph::fill(out_.slews_, vertices, {}, executor);
            graph::fill(out_.happens_, vertices, std::uint8_t(0b1111));
            mark_vertices();
            graph::fill(out_.edges_, graph_.edges().size(), {}, executor);
            if (in_.options.statistical)
                graph::fill(out_.variation_, graph_.edges().size(), no_variation(), executor);
            if (in_.options.moments)
                graph::fill(out_.skew_, graph_.edges().size(), {}, executor);
            if (in_.options.transitions)
                graph::fill(out_.slew_spreads_, vertices, {}, executor);
            if (in_.options.transitions && in_.options.moments)
                graph::fill(out_.slew_skews_, vertices, {}, executor);
            std::vector<EdgeId> latch_edges;
            for (std::uint32_t level = 0; level < graph_.level_count(); ++level)
            {
                const auto vs = graph_.level_vertices(level);
                auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t i = begin; i < end; ++i)
                        vertex(vs[i]);
                };
                if (executor && vs.size() > 64)
                    executor->parallel_for(vs.size(), 64, body);
                else
                    body(0, vs.size());
            }
            // Latch D -> Q edges are timed once every slew is known; they add
            // nothing to Q's slew (its clock edge sets it).
            for (VertexId v = 0; v < vertices; ++v)
                graph_.for_each_in(v,
                                   [&](EdgeId e)
                                   {
                                       if (graph_.edges()[e].latch_d_q)
                                           latch_edges.push_back(e);
                                   });
            for (EdgeId e : latch_edges)
                if (passes_of(e))
                {
                    Varied varied;
                    time(e, varied);
                }
        }

        enum : std::uint16_t
        {
            extrapolated = 1,
            unsettled = 2,
            varied = 4,
            unvaried = 8, // DelayCalc::lacks_variation() reads it
            tabled = 32, // DelayCalc::lacks_currents() reads it
            by_currents = 64,
            moments = 128,
            skewed = 256,
        };

        void count_poor(std::uint16_t poor, bool add)
        {
            Stats &stats = out_.stats_;
            for (const auto &[bit, total] : {std::pair{extrapolated, &stats.extrapolated_edges}, {unsettled, &stats.unsettled_edges},
                                             {varied, &stats.varied_edges}, {unvaried, &stats.unvaried_edges},
                                             {tabled, &stats.table_edges}, {by_currents, &stats.current_edges},
                                             {moments, &stats.moment_edges}, {skewed, &stats.skewed_edges}})
                if (poor & bit)
                    *total += add ? std::size_t(1) : std::size_t(-1);
        }

        // What statistical timing knows of an edge: varied or unvaried, for a
        // cell edge with a delay, moments and skewed.
        std::uint16_t variation_bits(EdgeId e) const
        {
            if (!in_.options.statistical || graph_.edges()[e].kind != graph::EdgeKind::cell)
                return 0;
            const EdgeTiming t = out_.edge(e);
            bool timed = false, missing = false, by_moments = false, beyond = false;
            for (int mm : {early, late})
            {
                bool any = false;
                for (int i : {rise, fall})
                    for (int o : {rise, fall})
                        if (t.has(mm, i, o))
                        {
                            any = true;
                            const double s = out_.variation_[e].sigma[mm][i][o];
                            missing |= !(s >= 0);
                            if (in_.options.moments && s > 0)
                                beyond |= std::abs(out_.skew_[e].third[mm][i][o]) >= s * s * s;
                        }
                if (any)
                    by_moments |= in_.options.moments && has_moments(*out_.arc(e, mm));
                timed |= any;
            }
            return !timed ? 0 : static_cast<std::uint16_t>((missing ? unvaried : varied) | (by_moments ? moments : 0) | (beyond ? skewed : 0));
        }

        // With currents asked for: whether a cell edge's delays all come from
        // them.
        std::uint8_t current_bits(EdgeId e) const
        {
            if (!out_.currents_ || graph_.edges()[e].kind != graph::EdgeKind::cell)
                return 0;
            const EdgeTiming t = out_.edge(e);
            bool timed = false, missing = false;
            for (int mm : {early, late})
                for (int o : {rise, fall})
                    if (t.has(mm, rise, o) || t.has(mm, fall, o))
                    {
                        timed = true;
                        missing |= !out_.currents(*out_.arc(e, mm), o);
                    }
            return !timed ? 0 : missing ? tabled : by_currents;
        }

        // Keeps poor_ and the counts with an edge's timing.
        void mark_poor(EdgeId e)
        {
            const PackedTiming &t = out_.edges_[e];
            const std::uint16_t now = static_cast<std::uint16_t>((t.beyond() > static_cast<float>(in_.options.extrapolation_warn) ? extrapolated : 0) | (t.unsettled() ? unsettled : 0) |
                                                               variation_bits(e) | current_bits(e));
            const std::uint16_t old = std::exchange(out_.poor_[e], now);
            if (now == old)
                return;
            count_poor(old, false);
            count_poor(now, true);
        }

        // Statistical timing with nothing that varies would be the plain one
        // under another name.
        // A net's driver has to take each of its loads past the threshold.
        Result<void> check_crossings() const
        {
            const graph::NetCrossing *first = nullptr;
            std::set<EdgeId> all;
            for (int mm : {early, late})
                if (const auto &crossings = in_.binding[mm]->crossings)
                    for (const graph::NetCrossing &one : *crossings)
                    {
                        if (one.excepted) // measured where the driver's swing ends
                            continue;
                        const netlist::FlatPin &load = n_.pins()[graph_.vertices()[graph_.edges()[one.edge].to].pin];
                        const Overrides::Given *given = out_.overrides_ ? out_.overrides_->delay(one.edge) : nullptr;
                        const bool never = std::ranges::any_of(std::array{rise, fall},
                                                               [&](int rf)
                                                               {
                                                                   return out_.edge(one.edge).has(mm, rf, rf) && !out_.ideal(load.net) && !(given && given->value[mm][rf] == given->value[mm][rf]) &&
                                                                          !switches(out_.thresholds(mm, load.instance), rf, one);
                                                               });
                        if (never && all.insert(one.edge).second && !first)
                            first = &one;
                    }
            if (!first)
                return {};
            const graph::Edge &edge = graph_.edges()[first->edge];
            return fail("STA-UPF-025", std::format("{} never switches {}, whose supply has {:g} times its voltage{}: a level shifter is missing between them", n_.pin_name(graph_.vertices()[edge.from].pin),
                                                   n_.pin_name(graph_.vertices()[edge.to].pin), first->ratio, all.size() > 1 ? std::format(" (the first of {} such connections)", all.size()) : ""));
        }

        Result<void> check_variation() const
        {
            const Stats &stats = out_.stats_;
            if (stats.varied_edges || !stats.unvaried_edges || !in_.options.variation_expected)
                return {};
            return fail("STA-VAR-001", "statistical_timing is on, but nothing says how much any cell's delay varies: its libraries have no LVF tables "
                                       "(such as ocv_sigma_cell_rise), and the corner has no StaCellVariation that fits");
        }

        void count()
        {
            Stats &stats = out_.stats_;
            stats.nets = n_.live_nets();
            graph::fill(out_.poor_, graph_.edges().size());
            for (EdgeId e = 0; e < graph_.edges().size(); ++e)
                if (!graph_.edges()[e].removed)
                {
                    ++stats.edges;
                    mark_poor(e);
                }
            for (const DelayCalc::NetLoad &load : out_.nets_)
                stats.nets_without_rc += without_rc(load);
        }

        void report() const
        {
            const Stats &stats = out_.stats_;
            if (!messages_)
                return;
            const auto first = [&](std::uint16_t what)
            {
                const auto it = std::ranges::find_if(out_.poor_, [&](std::uint16_t p) { return (p & what) != 0; });
                const graph::Edge &edge = graph_.edges()[static_cast<std::size_t>(it - out_.poor_.begin())];
                return std::format("{} -> {}", n_.pin_name(graph_.vertices()[edge.from].pin), n_.pin_name(graph_.vertices()[edge.to].pin));
            };
            if (stats.extrapolated_edges)
                messages_->report("STA-DLY-001", util::Severity::warning,
                                  std::format("{} arc(s) were looked up more than {:g}% of an axis beyond their tables (first {}); "
                                              "their values are extrapolated",
                                              stats.extrapolated_edges, in_.options.extrapolation_warn * 100, first(extrapolated)));
            if (stats.unsettled_edges || unsettled_drives_)
                messages_->report("STA-DLY-007", util::Severity::warning,
                                  std::format("the effective capacitance of {} arc(s) and {} driving cell case(s) didn't settle in {} "
                                              "passes{}; the last value is used",
                                              stats.unsettled_edges, unsettled_drives_, max_ceff_iterations,
                                              !stats.unsettled_edges ? "" : std::format(" (first {})", first(unsettled))));
            if (stats.varied_edges && !in_.options.variation_expected)
                messages_->report("STA-VAR-012", util::Severity::info,
                                  "timing is statistical, as the libraries (LVF) or the corner say how much cells vary: slack is statistical_sigmas standard deviations "
                                  "worse than its mean; sta_set_option statistical_timing off turns it off");
            if (stats.unvaried_edges && out_.varies())
                messages_->report("STA-VAR-002", util::Severity::warning,
                                  std::format("statistical timing has no variation for {} of {} cell arc(s) (first {}): their delays count as exact",
                                              stats.unvaried_edges, stats.unvaried_edges + stats.varied_edges, first(unvaried)));
            if (const auto &patterns = out_.ratios_.unmatched(); !patterns.empty())
                messages_->report("STA-VAR-003", util::Severity::warning,
                                  std::format("{} name(s) in the corner's cell variations match no library cell (first {})", patterns.size(), patterns.front()));
            if (stats.moment_edges)
                messages_->report("STA-VAR-014", util::Severity::info,
                                  std::format("{} cell arc(s) have a mean shift, standard deviation or skewness in their library (LVF), which count in slack; "
                                              "sta_set_option lvf_moments false leaves them out",
                                              stats.moment_edges));
            if (stats.skewed_edges)
                messages_->report("STA-VAR-015", util::Severity::warning,
                                  std::format("{} cell arc(s) have a delay with a skewness of 1 or more either way in their library (first {}): slack counts only part of it "
                                              "(at most 0.88 at 3 statistical_sigmas)",
                                              stats.skewed_edges, first(skewed)));
            if (stats.current_edges)
                messages_->report("STA-DLY-011", util::Severity::info,
                                  std::format("{} of {} cell arc(s) are timed from their library's output currents (CCS){}; sta_set_option delay_calc_model nldm "
                                              "times every cell from its delay tables, which is faster",
                                              stats.current_edges, stats.table_edges + stats.current_edges,
                                              !stats.table_edges ? "" : std::format(", the others, which have none, from their delay tables (first {})", first(tabled))));
            if (stats.table_edges && in_.options.currents_expected)
                messages_->report("STA-DLY-010", util::Severity::warning,
                                  std::format("delay_calc_model is ccs, but {} of {} cell arc(s) have no output currents in their library that can be used (first {}): "
                                              "their delay tables time them",
                                              stats.table_edges, stats.table_edges + stats.current_edges, first(tabled)));
            if (stats.nets_without_rc)
                messages_->report("STA-DLY-002", util::Severity::info,
                                  std::format("{} of {} net(s) have no RC (no NetParasitics at the RC corner, no set_load): "
                                              "timed with their pin loads only",
                                              stats.nets_without_rc, stats.nets));
        }
    };

    void DelayCalc::port_slew(Index port, double (&s)[2][2]) const
    {
        const PortDrive *any = drive(port);
        const auto launches = read_.launches.find(port);
        for (int mm : {early, late})
            for (int rf : {rise, fall})
            {
                const double general = any && any->kind[mm][rf] != DriveKind::none ? any->slew[mm][rf] : 0.0;
                double worst = no_value;
                if (launches != read_.launches.end())
                    for (const auto &[clock, clock_fall] : launches->second)
                    {
                        double own = general;
                        for (const ClockDrive &d : clock_drives_)
                            if (d.port == port && d.clock == clock && d.clock_fall == clock_fall && d.drive.kind[mm][rf] != DriveKind::none)
                                own = d.drive.slew[mm][rf];
                        merge(worst, own, mm);
                    }
                s[mm][rf] = worst == worst ? worst : general;
            }
    }

    std::optional<DrivingPin> driving_pin(const le::StaDrivingCellData &data, std::span<const le::liberty::CompiledLibrary *const> libraries)
    {
        for (const le::liberty::CompiledLibrary *library : libraries)
        {
            const le::liberty::CompiledCell *cell = data.library.empty() || library->name() == data.library ? library->cell(data.lib_cell) : nullptr;
            if (!cell)
                continue;
            int to = -1;
            if (!data.pin.empty())
                to = cell->pin(data.pin);
            else
                for (std::size_t i = 0; i < cell->pins.size(); ++i)
                    if (cell->pins[i].direction == le::LibertyPinDirection::OUTPUT || cell->pins[i].direction == le::LibertyPinDirection::INOUT)
                    {
                        if (to >= 0)
                            return std::nullopt; // more than one output: -pin is needed
                        to = static_cast<int>(i);
                    }
            return to < 0 ? std::nullopt : std::optional(DrivingPin{cell, library, to});
        }
        return std::nullopt;
    }

    double DelayCalc::load(graph::VertexId driver, int mm, int rf) const
    {
        const netlist::Index net = graph_->netlist().pins()[graph_->vertices()[driver].pin].net;
        return net == netlist::none ? 0.0 : std::max(0.0, nets_[net].total[mm][rf] - own_cap_[driver].v[mm][rf]);
    }

    const le::liberty::CompiledPin *DelayCalc::lib_pin(netlist::Index pin, int mm) const
    {
        const netlist::FlatNetlist &n = graph_->netlist();
        const netlist::FlatPin &p = n.pins()[pin];
        if (p.is_port())
            return nullptr;
        const le::liberty::CompiledCell *cell = binding_[mm]->cells[p.instance];
        if (!cell)
            return nullptr;
        const le::liberty::CompiledCell *base = binding_[mm]->leaves->leaves[p.instance].cell;
        const int index = cell == base ? p.lib_pin : cell->pin(p.name);
        return index >= 0 && static_cast<std::size_t>(index) < cell->pins.size() ? &cell->pins[static_cast<std::size_t>(index)] : nullptr;
    }

    double DelayCalc::pin_capacitance(netlist::Index pin, int mm, int rf) const
    {
        if (graph_->netlist().pins()[pin].is_port())
        {
            const auto it = read_.port_loads.find(pin);
            return it == read_.port_loads.end() ? 0.0 : it->second.pin[mm][rf];
        }
        const le::liberty::CompiledPin *lp = lib_pin(pin, mm);
        return lp ? (rf == rise ? lp->rise_capacitance : lp->fall_capacitance) : 0.0;
    }

    double DelayCalc::port_wire_capacitance(netlist::Index port, int mm, int rf) const
    {
        const auto it = read_.port_loads.find(port);
        return it == read_.port_loads.end() ? 0.0 : it->second.wire[mm][rf];
    }

    bool DelayCalc::wire_given(netlist::Index net, int mm, int rf) const
    {
        const auto it = read_.net_loads.find(net);
        return it != read_.net_loads.end() && it->second.set[mm][rf];
    }

    bool DelayCalc::pins_in_wire(netlist::Index net, int mm, int rf) const
    {
        const auto it = read_.net_loads.find(net);
        return it != read_.net_loads.end() && it->second.set[mm][rf] && it->second.subtract[mm][rf];
    }

    const Wave *DelayCalc::wave(graph::VertexId driver, int mm, int rf) const
    {
        const std::uint32_t i = currents_ ? driver_reduced_[driver] : graph::none;
        return i != graph::none && reduced_[i].resistive[mm][rf] && waves_[i].of[mm][rf].given ? &waves_[i].of[mm][rf] : nullptr;
    }

    std::optional<LoadedArcDelay> DelayCalc::cell_case(graph::EdgeId e, int mm, int in_rf, int out_rf, double slew, Wave *wave) const
    {
        const graph::Edge &edge = graph_->edges()[e];
        return cell_timing(*this, *arc(e, mm), thresholds(mm, graph_->netlist().pins()[graph_->vertices()[edge.from].pin].instance), edge.to, mm, in_rf, out_rf,
                           slew, wave);
    }

    Variation DelayCalc::case_variation(graph::EdgeId e, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay &delay) const
    {
        if (!options_.statistical)
            return {};
        const netlist::Index instance = graph_->netlist().pins()[graph_->vertices()[graph_->edges()[e].from].pin].instance;
        Variation out = arc_variation(*arc(e, mm), thresholds(mm, instance), mm, in_rf, out_rf, slew, delay, ratios_.of(binding_[mm]->library_cell(instance)), options_.moments, options_.transitions);
        if (out.sigma != out.sigma)
            out.sigma = 0;
        return out;
    }

    SlewVariation DelayCalc::slew_variation(graph::VertexId v, int mm, int rf) const
    {
        if (slew_spreads_.empty())
            return {};
        SlewVariation out{.variance = slew_spreads_[v].variance[mm][rf], .common = slew_spreads_[v].common[mm][rf]};
        if (!slew_skews_.empty())
        {
            const SlewSkew &skew = slew_skews_[v];
            out.third = skew.third[mm][rf];
            out.slews = skew.slews[mm][rf];
            out.arrivals = skew.arrivals[mm][rf];
        }
        return out;
    }

    SlewSlopes DelayCalc::slew_slopes(graph::EdgeId e, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay *at, const SlewVariation &in) const
    {
        // Over one standard deviation towards less slack, as tables bend; early, at most half the slew.
        const double step = mm == late ? std::sqrt(in.variance) : -std::min(std::sqrt(in.variance), slew / 2);
        if (step == 0)
            return {};
        SlewSlopes out;
        if (at)
        {
            if (const auto moved = cell_case(e, mm, in_rf, out_rf, slew + step))
                out = {.delay = (moved->delay - at->delay) / step, .slew = (moved->slew - at->slew) / step};
        }
        else if (const netlist::Index net = graph_->netlist().pins()[graph_->vertices()[graph_->edges()[e].to].pin].net; net == netlist::none || !nets_[net].ideal)
        {
            // Of ramps, as a waveform has no other slew.
            const WireTiming here = net_case(e, mm, out_rf, slew, nullptr), moved = net_case(e, mm, out_rf, slew + step, nullptr);
            out = {.delay = (moved.delay - here.delay) / step, .slew = (moved.slew - here.slew) / step};
        }
        // A delay that is given doesn't depend on the slew.
        if (const Overrides::Given *given = overrides_ ? overrides_->delay(e) : nullptr; given && given->value[mm][out_rf] == given->value[mm][out_rf])
            out.delay = 0;
        return out;
    }

    CarriedVariation DelayCalc::carried_case(graph::EdgeId e, int mm, int in_rf, int out_rf, double slew, const LoadedArcDelay *at, const SlewVariation &in) const
    {
        Variation own;
        if (at)
        {
            // A ratio is of the delay given.
            LoadedArcDelay with_given = *at;
            if (const Overrides::Given *given = overrides_ ? overrides_->delay(e) : nullptr; given && given->value[mm][out_rf] == given->value[mm][out_rf])
                with_given.delay = given->value[mm][out_rf];
            own = case_variation(e, mm, in_rf, out_rf, slew, with_given);
        }
        return carried(own, in, slew_slopes(e, mm, in_rf, out_rf, slew, at, in));
    }

    SlewVariation DelayCalc::port_slew_variation(netlist::Index port, int mm, int rf) const
    {
        const auto of = [&](const PortDrive *drive)
        { return drive ? carried({.sigma = drive->sigma[mm][rf], .third = drive->third[mm][rf], .slew_sigma = drive->slew_sigma[mm][rf]}, {}, {}).slew : SlewVariation{}; };
        const auto launches = read_.launches.find(port);
        if (launches == read_.launches.end() || launches->second.empty())
            return of(drive(port));
        std::optional<SlewVariation> out;
        for (const auto &[clock, clock_fall] : launches->second)
        {
            const SlewVariation own = of(drive_for(port, clock, clock_fall, mm, rf));
            out = out ? worst(*out, own, mm) : own;
        }
        return *out;
    }

    bool DelayCalc::slew_given(graph::VertexId v, int mm, int rf) const
    {
        const netlist::Index net = graph_->netlist().pins()[graph_->vertices()[v].pin].net;
        const double given = overrides_ ? overrides_->transition(v, mm, rf) : no_value;
        return given == given || (net != netlist::none && nets_[net].ideal) || std::ranges::binary_search(clock_slews_, v, {}, &IdealSlew::vertex);
    }

    WireTiming DelayCalc::net_case(graph::EdgeId e, int mm, int rf, double slew, const Wave *wave) const
    {
        const graph::Edge &edge = graph_->edges()[e];
        const auto measured = [&](VertexId v) -> const Thresholds & { return thresholds(mm, graph_->netlist().pins()[graph_->vertices()[v].pin].instance); };
        return net_timing(*this, e, mm, rf, slew, wave, measured(edge.from), measured(edge.to));
    }

    const CrosstalkDelta *DelayCalc::crosstalk(graph::EdgeId e) const
    {
        if (!crosstalk_)
            return nullptr;
        const auto it = std::ranges::lower_bound(*crosstalk_, e, {}, &CrosstalkDelta::edge);
        return it != crosstalk_->end() && it->edge == e ? &*it : nullptr;
    }

    parasitics::PiModel DelayCalc::driver_load(graph::VertexId driver, int mm, int rf) const
    {
        if (const std::uint32_t i = driver_reduced_[driver]; i != graph::none && reduced_[i].resistive[mm][rf])
            return reduced_[i].pi[mm][rf];
        return {.c_near = load(driver, mm, rf)};
    }

    const WireMoments *DelayCalc::wire(graph::EdgeId e, int mm, int rf) const
    {
        const std::uint32_t i = edge_moments_[e];
        if (i == graph::none || !reduced_[driver_reduced_[graph_->edges()[e].from]].resistive[mm][rf])
            return nullptr;
        return &load_moments_[i].at[mm][rf];
    }

    WireModel DelayCalc::wire_model(graph::EdgeId e, int mm, int rf) const
    {
        const WireMoments *moments = wire(e, mm, rf);
        return !moments          ? WireModel{}
               : options_.elmore ? WireModel::elmore(moments->m1)
                                 : WireModel::of(*moments);
    }

    const le::liberty::CompiledArc *DelayCalc::arc(graph::EdgeId e, int mm) const
    {
        const graph::Edge &edge = graph_->edges()[e];
        const netlist::Index instance = graph_->netlist().pins()[graph_->vertices()[edge.from].pin].instance;
        const int index = binding_[mm]->edge_arc(e);
        if (edge.kind != graph::EdgeKind::cell || instance == netlist::none || index < 0 || !binding_[mm]->cells[instance])
            return nullptr;
        return &binding_[mm]->cells[instance]->arcs[static_cast<std::size_t>(index)];
    }

    const PortDrive *DelayCalc::drive(netlist::Index port) const
    {
        auto it = std::ranges::lower_bound(drives_, port, {}, &std::pair<netlist::Index, PortDrive>::first);
        return it != drives_.end() && it->first == port ? &it->second : nullptr;
    }

    const PortDrive *DelayCalc::drive_for(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const
    {
        if (!clock.empty())
            for (const ClockDrive &d : clock_drives_)
                if (d.port == port && d.clock == clock && d.clock_fall == clock_fall && d.drive.kind[mm][rf] != DriveKind::none)
                    return &d.drive;
        return drive(port);
    }

    double DelayCalc::drive_delay(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const
    {
        const PortDrive *found = drive_for(port, clock, clock_fall, mm, rf);
        return found ? found->delay[mm][rf] : 0.0;
    }

    Variation DelayCalc::drive_variation(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const
    {
        const PortDrive *found = drive_for(port, clock, clock_fall, mm, rf);
        return found ? Variation{.sigma = found->sigma[mm][rf], .third = found->third[mm][rf]} : Variation{};
    }

    Result<std::shared_ptr<const DelayCalc>> DelayCalc::run(const le::Root &root, const Inputs &inputs, util::Executor *executor,
                                                            util::MessageLog *messages)
    {
        auto out = std::make_shared<DelayCalc>();
        util::HeldMessages held;
        const auto done = Calculator(root, inputs, &held, *out).run(executor);
        held.send(messages);
        if (!done)
            return std::unexpected(done.error());
        return out;
    }

    Result<std::shared_ptr<const DelayCalc>> DelayCalc::update(const le::Root &root, std::shared_ptr<const DelayCalc> previous, const Inputs &inputs,
                                                               std::span<const netlist::Index> nets, std::size_t full_above, util::Executor *executor,
                                                               util::MessageLog *messages, DelayChanges &changes)
    {
        changes = {};
        // The leaves with another cell in either binding.
        const auto swapped = [&]() -> std::optional<std::vector<Index>>
        {
            std::vector<Index> out;
            for (int mm : {early, late})
            {
                if (previous->binding_[mm] == inputs.binding[mm])
                    continue;
                const auto leaves = graph::rebound_leaves(*previous->binding_[mm], *inputs.binding[mm], changes.graph);
                if (!leaves)
                    return std::nullopt;
                std::vector<Index> both;
                std::ranges::set_union(out, *leaves, std::back_inserter(both));
                out = std::move(both);
            }
            return out;
        };
        const auto same_graph = [&]
        {
            auto other = graph::difference(*previous->graph_, *inputs.graph);
            if (!other)
                return false;
            changes.graph = std::move(*other);
            // Places of loads that went to other drivers are left behind.
            return previous->load_moments_.size() <= 2 * inputs.graph->edges().size() && previous->reduced_.size() <= 2 * inputs.graph->vertices().size();
        };
        const auto same_passes = [&]
        {
            const auto &a = previous->passes_, &b = inputs.passes;
            return a == b || (a && b && graph::GraphChanges::same(*a, *b, changes.graph.edges, changes.graph.gone_edges));
        };
        std::optional<std::vector<Index>> leaves;
        if (previous && same_graph() &&
            previous->library_owner_ == inputs.library_owner && previous->libraries_ == inputs.libraries && previous->options_ == inputs.options &&
            same_passes() && previous->rc_corner_[early] == inputs.rc_corner[early] && previous->rc_corner_[late] == inputs.rc_corner[late] && (leaves = swapped()))
        {
            std::shared_ptr<DelayCalc> out = util::reuse(std::move(previous));
            util::HeldMessages held;
            const auto done = Calculator(root, inputs, &held, *out).update(nets, *leaves, full_above, executor, changes);
            if (!done || *done)
                held.send(messages);
            if (!done)
                return std::unexpected(done.error());
            if (*done)
                return out;
        }
        changes = {.full = true, .graph = {}, .edges = {}, .slews = {}, .ports = {}, .nets = {}, .vertices = inputs.graph->vertices().size()};
        return run(root, inputs, executor, messages);
    }
}
