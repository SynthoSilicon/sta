#include "delaycalc/delay_calc.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <set>
#include <unordered_map>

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

        void merge(double &into, double value, int mm)
        {
            if (value != value)
                return;
            if (into != into)
                into = value;
            else
                into = mm == late ? std::max(into, value) : std::min(into, value);
        }
    }

    class Calculator
    {
    public:
        Calculator(const le::Root &root, const Inputs &in, util::MessageLog *messages, DelayCalc &out)
            : root_(root), in_(in), messages_(messages), out_(out), graph_(*in.graph), n_(graph_.netlist()), measure_(out.port_thresholds_)
        {
            out_.graph_ = in_.graph;
            out_.binding_[early] = in_.binding[early];
            out_.binding_[late] = in_.binding[late];
            out_.library_owner_ = in_.library_owner;
            out_.options_ = in_.options;
            out_.port_thresholds_ = transition_measure(in_.options);
        }

        Result<void> run(util::Executor *executor)
        {
            cache_thresholds();
            read_port_constraints();
            compute_loads(executor);
            mark_ideal();
            if (auto reduced = reduce_nets(executor); !reduced)
                return reduced;
            compute_drives();
            propagate(executor);
            report();
            return {};
        }

    private:
        const le::Root &root_;
        const Inputs &in_;
        util::MessageLog *messages_;
        DelayCalc &out_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        // SDC transitions are measured between the transition_*_pct options,
        // with no derate.
        const Thresholds &measure_;
        // Driving cells whose effective capacitance didn't settle.
        std::size_t unsettled_drives_ = 0;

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

        // set_load on ports (pin load, wire load) and nets, by flat pin / net.
        struct PortLoad
        {
            double pin[2][2] = {};
            double wire[2][2] = {};
        };
        struct NetSetLoad
        {
            double value[2][2] = {};
            bool set[2][2] = {};
            bool subtract[2][2] = {};
        };
        std::unordered_map<Index, PortLoad> port_loads_;
        std::unordered_map<Index, NetSetLoad> net_loads_;
        std::unordered_map<Index, int> port_fanouts_;

        // Each vertex's index into the ideal clock networks' slews, or none.
        std::vector<std::uint32_t> clock_slew_;
        std::vector<std::uint8_t> starts_;

        void cache_thresholds()
        {
            std::unordered_map<const liberty::CompiledLibrary *, std::uint32_t> index;
            for (int mm : {early, late})
            {
                const auto &libraries = in_.binding[mm]->libraries;
                out_.leaf_thresholds_[mm].resize(libraries.size());
                for (std::size_t i = 0; i < libraries.size(); ++i)
                {
                    auto [it, added] = index.try_emplace(libraries[i], static_cast<std::uint32_t>(out_.library_thresholds_.size()));
                    if (added)
                        out_.library_thresholds_.push_back(Thresholds::of(libraries[i]));
                    out_.leaf_thresholds_[mm][i] = it->second;
                }
            }
        }

        // A leaf pin's library pin in the corner's binding, or null.
        const liberty::CompiledPin *lib_pin(int mm, Index pin) const
        {
            const netlist::FlatPin &p = n_.pins()[pin];
            if (p.is_port())
                return nullptr;
            const liberty::CompiledCell *cell = in_.binding[mm]->cells[p.instance];
            if (!cell)
                return nullptr;
            const liberty::CompiledCell *base = n_.instances()[p.instance].cell;
            int index = cell == base ? p.lib_pin : cell->pin(p.name);
            return index >= 0 && static_cast<std::size_t>(index) < cell->pins.size() ? &cell->pins[index] : nullptr;
        }

        double pin_cap(int mm, int rf, Index pin) const
        {
            if (n_.pins()[pin].is_port())
            {
                auto it = port_loads_.find(pin);
                return it == port_loads_.end() ? 0.0 : it->second.pin[mm][rf];
            }
            const liberty::CompiledPin *lp = lib_pin(mm, pin);
            return lp ? (rf == rise ? lp->rise_capacitance : lp->fall_capacitance) : 0.0;
        }

        void read_port_constraints()
        {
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
        }

        void compute_loads(util::Executor *executor)
        {
            const auto &nets = n_.nets();
            out_.nets_.assign(nets.size(), {});
            auto body = [&](std::size_t begin, std::size_t end)
            {
                for (std::size_t k = begin; k < end; ++k)
                {
                    const Index net = static_cast<Index>(k);
                    DelayCalc::NetLoad &load = out_.nets_[k];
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
                }
            };
            if (executor)
                executor->parallel_for(nets.size(), 256, body);
            else
                body(0, nets.size());
            // Each driver's own pin capacitance, which its load leaves out.
            out_.own_cap_.assign(graph_.vertices().size(), {});
            for (VertexId v = 0; v < graph_.vertices().size(); ++v)
            {
                const graph::Vertex &vertex = graph_.vertices()[v];
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        out_.own_cap_[v].v[mm][rf] = vertex.drives ? pin_cap(mm, rf, vertex.pin) : 0.0;
            }
        }

        // set_ideal_network: the nets of its pins and ports, its nets, and
        // (without -no_propagate) every net reached from them through
        // combinational cells. set_ideal_transition on a pin of an ideal net
        // gives the net's slew.
        void mark_ideal()
        {
            const sdc::CompiledSdc *sdc = in_.sdc.get();
            std::vector<Index> work;
            auto mark = [&](Index net, bool propagate)
            {
                if (net == netlist::none || out_.nets_[net].ideal)
                    return;
                out_.nets_[net].ideal = true;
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
                                            const liberty::CompiledCell *cell = n_.instances()[inst].cell;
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
                                    out_.nets_[net].ideal_slew[mm][rf] = measure_.to_canonical(d.value, rf);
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

        // A network as delay calculation sees it: NetRc's, or a reduced-only
        // net's pi model as two nodes (the driver, and every other pin).
        struct Network
        {
            const parasitics::NetRc &rc;
            Index driver;

            std::optional<std::uint32_t> node(Index pin) const
            {
                if (rc.reduced_only())
                    return pin == driver ? 0u : 1u;
                return rc.node_of(pin);
            }
            std::vector<double> wire_caps(double coupling_factor) const
            {
                std::vector<double> caps = rc.ground_caps(coupling_factor);
                if (!rc.reduced_only())
                    return caps;
                double couplings = 0;
                for (double c : caps)
                    couplings += c;
                return {rc.reduced->c_near, rc.reduced->c_far + couplings};
            }
            Result<parasitics::Moments> moments(std::uint32_t at, const std::vector<double> &caps) const
            {
                if (!rc.reduced_only())
                    return rc.moments(at, caps);
                const std::uint32_t a[] = {0}, b[] = {1};
                const double ohms[] = {rc.reduced->r}; // scaled already
                return parasitics::moments(2, {.a = a, .b = b, .ohms = ohms}, caps, at);
            }
        };

        // Reduces every net with resistance, once per driver.
        Result<void> reduce_nets(util::Executor *executor)
        {
            out_.driver_reduced_.assign(graph_.vertices().size(), graph::none);
            out_.edge_moments_.assign(graph_.edges().size(), graph::none);
            if (!in_.parasitics)
                return {};
            std::vector<Reduction> work;
            std::uint32_t loads = 0;
            for (VertexId v = 0; v < graph_.vertices().size(); ++v)
            {
                const graph::Vertex &vertex = graph_.vertices()[v];
                const Index net = n_.pins()[vertex.pin].net;
                if (!vertex.drives || net == netlist::none || out_.nets_[net].ideal)
                    continue;
                Reduction r{v, net, {}};
                for (int mm : {early, late})
                    if (in_.rc_corner[mm])
                        if (auto rc = in_.parasitics->find(net, *in_.rc_corner[mm]); rc && (!rc->res_a.empty() || rc->reduced_only()))
                            r.rc[mm] = std::move(rc);
                if (!r.rc[early] && !r.rc[late])
                    continue;
                out_.driver_reduced_[v] = static_cast<std::uint32_t>(work.size());
                work.push_back(std::move(r));
                graph_.for_each_out(v,
                                    [&](EdgeId e)
                                    {
                                        if (graph_.edges()[e].kind == graph::EdgeKind::net)
                                            out_.edge_moments_[e] = loads++;
                                    });
            }
            out_.reduced_.assign(work.size(), {});
            out_.load_moments_.assign(loads, {});
            std::vector<std::optional<Error>> errors(work.size());
            auto body = [&](std::size_t begin, std::size_t end)
            {
                for (std::size_t i = begin; i < end; ++i)
                    if (auto done = reduce(work[i], out_.reduced_[i]); !done)
                        errors[i] = std::move(done.error());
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
                const Network network{*r.rc[mm], driver};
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
        bool driving_cell(const le::StaDrivingCellData &d, Index port, PortDrive &drive, int mm, int rf)
        {
            const liberty::CompiledCell *cell = nullptr;
            const liberty::CompiledLibrary *library = nullptr;
            for (const liberty::CompiledLibrary *lib : in_.libraries)
                if ((d.library.empty() || lib->name() == d.library) && (cell = lib->cell(d.lib_cell)))
                {
                    library = lib;
                    break;
                }
            if (!cell)
                return false;
            int to = -1;
            if (!d.pin.empty())
                to = cell->pin(d.pin);
            else
                for (std::size_t i = 0; i < cell->pins.size(); ++i)
                    if (cell->pins[i].direction == le::LibertyPinDirection::OUTPUT || cell->pins[i].direction == le::LibertyPinDirection::INOUT)
                    {
                        if (to >= 0)
                            return false; // more than one output: -pin is needed
                        to = static_cast<int>(i);
                    }
            if (to < 0)
                return false;
            const int from = d.from_pin.empty() ? -1 : cell->pin(d.from_pin);
            const Thresholds t = Thresholds::of(library);
            const parasitics::PiModel load = out_.driver_load(graph_.vertex(port, true), mm, rf);
            double delay = no_value, slew = no_value;
            for (const liberty::CompiledArc &arc : cell->arcs)
            {
                if (arc.to_pin != to || graph::is_check(arc.timing_type) || (from >= 0 && arc.from_pin != from))
                    continue;
                const Transitions tr = transitions(arc);
                for (int in_rf : {rise, fall})
                {
                    if (!tr.has[in_rf][rf])
                        continue;
                    const double input = measure_.to_canonical(in_rf == rise ? d.input_transition_rise : d.input_transition_fall, in_rf);
                    if (auto r = arc_delay(arc, t, in_rf, rf, input, load))
                    {
                        merge(delay, r->delay, mm);
                        merge(slew, r->slew, mm);
                        unsettled_drives_ += !r->converged;
                    }
                }
            }
            if (delay != delay)
                return false;
            drive.kind[mm][rf] = DriveKind::driving_cell;
            drive.delay[mm][rf] = delay;
            drive.slew[mm][rf] = slew;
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

        // The clock edges arrivals at each port with a clocked drive come from
        // (an empty name: no clock).
        using Launch = std::pair<std::string, bool>;
        std::unordered_map<Index, std::set<Launch>> launches_;

        void read_launches(const sdc::CompiledSdc &sdc)
        {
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

        // A port's slew: the worst of the drives its arrivals use, which are
        // those set for their clock edge, else the one set for any.
        void port_slew(Index port, double (&s)[2][2]) const
        {
            const PortDrive *any = out_.drive(port);
            const auto launches = launches_.find(port);
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                {
                    const double general = any && any->kind[mm][rf] != DriveKind::none ? any->slew[mm][rf] : 0.0;
                    double worst = no_value;
                    if (launches != launches_.end())
                        for (const auto &[clock, clock_fall] : launches->second)
                        {
                            double own = general;
                            for (const ClockDrive &d : out_.clock_drives_)
                                if (d.port == port && d.clock == clock && d.clock_fall == clock_fall && d.drive.kind[mm][rf] != DriveKind::none)
                                    own = d.drive.slew[mm][rf];
                            merge(worst, own, mm);
                        }
                    s[mm][rf] = worst == worst ? worst : general;
                }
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
                                if (applies(d->min_max, mm) && applies(d->rf, rf) && !driving_cell(*d, port, *drive, mm, rf))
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

        // Which transitions happen at each vertex: bit `2 * mm + rf`. Case
        // analysis can leave only one, and the other's slew isn't merged.
        std::vector<std::uint8_t> happens_;

        void edge_timing(EdgeId e)
        {
            const graph::Edge &edge = graph_.edges()[e];
            EdgeTiming &t = out_.edges_[e];
            const VertexId u = edge.from, v = edge.to;
            const auto passes = [mask = passes_of(e)](int in_rf, int out_rf) { return (mask >> (2 * in_rf + out_rf) & 1) != 0; };
            for (int mm : {early, late})
            {
                if (edge.kind == graph::EdgeKind::net)
                {
                    const Index net = n_.pins()[graph_.vertices()[v].pin].net;
                    const Index from_inst = n_.pins()[graph_.vertices()[u].pin].instance;
                    const Index to_inst = n_.pins()[graph_.vertices()[v].pin].instance;
                    const Thresholds &drv = out_.thresholds(mm, from_inst), &rcv = out_.thresholds(mm, to_inst);
                    for (int rf : {rise, fall})
                    {
                        if (!passes(rf, rf))
                            continue;
                        const double s = out_.slews_[u].v[mm][rf];
                        if (net != netlist::none && out_.nets_[net].ideal)
                        {
                            t.delay[mm][rf][rf] = 0;
                            t.slew[mm][rf][rf] = out_.nets_[net].ideal_slew[mm][rf];
                            continue;
                        }
                        // From the driver's threshold to the receiver's.
                        const WireMoments *moments = out_.wire(e, mm, rf);
                        const WireModel wire = !moments              ? WireModel{}
                                             : in_.options.elmore ? WireModel::elmore(moments->m1)
                                                                  : WireModel::of(*moments);
                        const WireTiming w = wire_timing(wire, s, progress(drv.output[rf], rf), load_fractions(rcv, rf));
                        t.delay[mm][rf][rf] = w.delay;
                        t.slew[mm][rf][rf] = w.slew;
                    }
                    continue;
                }
                const Index inst = n_.pins()[graph_.vertices()[u].pin].instance;
                const liberty::CompiledArc *found = out_.arc(e, mm);
                if (!found)
                    continue;
                const liberty::CompiledArc &arc = *found;
                if (in_.options.disable_tristate && is_three_state(arc.timing_type))
                    continue;
                const Thresholds &th = out_.thresholds(mm, inst);
                const Transitions tr = transitions(arc);
                for (int out_rf : {rise, fall})
                {
                    const parasitics::PiModel load = out_.driver_load(v, mm, out_rf);
                    for (int in_rf : {rise, fall})
                    {
                        if (!tr.has[in_rf][out_rf] || !passes(in_rf, out_rf))
                            continue;
                        if (auto r = arc_delay(arc, th, in_rf, out_rf, out_.slews_[u].v[mm][in_rf], load))
                        {
                            t.delay[mm][in_rf][out_rf] = r->delay;
                            t.slew[mm][in_rf][out_rf] = r->slew;
                            t.beyond = std::max(t.beyond, r->beyond);
                            t.unsettled = t.unsettled || !r->converged;
                        }
                    }
                }
            }
        }

        void vertex(VertexId v)
        {
            DelayCalc::Slews &s = out_.slews_[v];
            for (auto &mm : s.v)
                for (double &x : mm)
                    x = no_value;
            // From transitions that don't happen: used only for want of others.
            DelayCalc::Slews unlikely = s;
            bool fed = false;
            graph_.for_each_in(v,
                               [&](EdgeId e)
                               {
                                   const graph::Edge &edge = graph_.edges()[e];
                                   if (edge.latch_d_q || !graph_.is_delay_edge(e) || !passes_of(e))
                                       return;
                                   fed = true;
                                   edge_timing(e);
                                   const EdgeTiming &t = out_.edges_[e];
                                   for (int mm : {early, late})
                                       for (int i : {rise, fall})
                                           for (int o : {rise, fall})
                                               merge((happens_[edge.from] >> (2 * mm + i) & 1 ? s : unlikely).v[mm][o], t.slew[mm][i][o], mm);
                               });
            std::uint8_t happens = 0;
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    if (s.v[mm][rf] == s.v[mm][rf])
                        happens |= static_cast<std::uint8_t>(1u << (2 * mm + rf));
                    else
                        s.v[mm][rf] = unlikely.v[mm][rf];
            // A startpoint makes both transitions.
            if (fed && !starts_[v])
                happens_[v] = happens;
            const graph::Vertex &vx = graph_.vertices()[v];
            const netlist::FlatPin &pin = n_.pins()[vx.pin];
            if (pin.is_port() && vx.drives)
                port_slew(vx.pin, s.v);
            if (pin.net != netlist::none && out_.nets_[pin.net].ideal)
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        s.v[mm][rf] = out_.nets_[pin.net].ideal_slew[mm][rf];
            if (const std::uint32_t i = clock_slew_[v]; i != graph::none)
            {
                const bool ideal_net = pin.net != netlist::none && out_.nets_[pin.net].ideal;
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        if (const double t = in_.clock_slews[i].transition[mm][rf]; t == t)
                            s.v[mm][rf] = measure_.to_canonical(t, rf);
                        else if (!ideal_net)
                            s.v[mm][rf] = 0;
            }
            for (auto &mm : s.v)
                for (double &x : mm)
                    if (x != x)
                        x = 0;
        }

        void propagate(util::Executor *executor)
        {
            const std::size_t vertices = graph_.vertices().size();
            out_.slews_.assign(vertices, {});
            happens_.assign(vertices, 0b1111);
            starts_.assign(vertices, 0);
            for (VertexId v : in_.starts)
                starts_[v] = 1;
            clock_slew_.assign(vertices, graph::none);
            for (std::size_t i = 0; i < in_.clock_slews.size(); ++i)
                clock_slew_[in_.clock_slews[i].vertex] = static_cast<std::uint32_t>(i);
            EdgeTiming empty;
            for (auto &a : empty.delay)
                for (auto &b : a)
                    for (double &x : b)
                        x = no_value;
            for (auto &a : empty.slew)
                for (auto &b : a)
                    for (double &x : b)
                        x = no_value;
            out_.edges_.assign(graph_.edges().size(), empty);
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
                    edge_timing(e);
        }

        void report()
        {
            Stats &stats = out_.stats_;
            stats.nets = n_.nets().size();
            std::string first_extrapolated, first_unsettled;
            const auto name = [&](EdgeId e)
            {
                return std::format("{} -> {}", n_.pin_name(graph_.vertices()[graph_.edges()[e].from].pin),
                                   n_.pin_name(graph_.vertices()[graph_.edges()[e].to].pin));
            };
            for (EdgeId e = 0; e < graph_.edges().size(); ++e)
            {
                if (graph_.edges()[e].removed)
                    continue;
                ++stats.edges;
                if (out_.edges_[e].beyond > in_.options.extrapolation_warn)
                {
                    if (stats.extrapolated_edges++ == 0)
                        first_extrapolated = name(e);
                }
                if (out_.edges_[e].unsettled && stats.unsettled_edges++ == 0)
                    first_unsettled = name(e);
            }
            for (std::size_t k = 0; k < n_.nets().size(); ++k)
                if (!out_.nets_[k].rc[late] && !out_.nets_[k].ideal)
                    ++stats.nets_without_rc;
            if (!messages_)
                return;
            if (stats.extrapolated_edges)
                messages_->report("STA-DLY-001", util::Severity::warning,
                                  std::format("{} arc(s) were looked up more than {:g}% of an axis beyond their tables (first {}); "
                                              "their values are extrapolated",
                                              stats.extrapolated_edges, in_.options.extrapolation_warn * 100, first_extrapolated));
            if (stats.unsettled_edges || unsettled_drives_)
                messages_->report("STA-DLY-007", util::Severity::warning,
                                  std::format("the effective capacitance of {} arc(s) and {} driving cell case(s) didn't settle in {} "
                                              "passes{}; the last value is used",
                                              stats.unsettled_edges, unsettled_drives_, max_ceff_iterations,
                                              first_unsettled.empty() ? "" : std::format(" (first {})", first_unsettled)));
            if (stats.nets_without_rc)
                messages_->report("STA-DLY-002", util::Severity::info,
                                  std::format("{} of {} net(s) have no RC (no NetParasitics at the RC corner, no set_load): "
                                              "timed with their pin loads only",
                                              stats.nets_without_rc, stats.nets));
        }
    };

    double DelayCalc::load(graph::VertexId driver, int mm, int rf) const
    {
        const netlist::Index net = graph_->netlist().pins()[graph_->vertices()[driver].pin].net;
        return net == netlist::none ? 0.0 : std::max(0.0, nets_[net].total[mm][rf] - own_cap_[driver].v[mm][rf]);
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

    const liberty::CompiledArc *DelayCalc::arc(graph::EdgeId e, int mm) const
    {
        const graph::Edge &edge = graph_->edges()[e];
        const netlist::Index instance = graph_->netlist().pins()[graph_->vertices()[edge.from].pin].instance;
        const int index = binding_[mm]->edge_arcs[e];
        if (edge.kind != graph::EdgeKind::cell || instance == netlist::none || index < 0 || !binding_[mm]->cells[instance])
            return nullptr;
        return &binding_[mm]->cells[instance]->arcs[static_cast<std::size_t>(index)];
    }

    const PortDrive *DelayCalc::drive(netlist::Index port) const
    {
        auto it = std::ranges::lower_bound(drives_, port, {}, &std::pair<netlist::Index, PortDrive>::first);
        return it != drives_.end() && it->first == port ? &it->second : nullptr;
    }

    double DelayCalc::drive_delay(netlist::Index port, std::string_view clock, bool clock_fall, int mm, int rf) const
    {
        if (!clock.empty())
            for (const ClockDrive &d : clock_drives_)
                if (d.port == port && d.clock == clock && d.clock_fall == clock_fall && d.drive.kind[mm][rf] != DriveKind::none)
                    return d.drive.delay[mm][rf];
        const PortDrive *any = drive(port);
        return any ? any->delay[mm][rf] : 0.0;
    }

    Result<std::shared_ptr<const DelayCalc>> DelayCalc::run(const le::Root &root, const Inputs &inputs, util::Executor *executor,
                                                            util::MessageLog *messages)
    {
        auto out = std::make_shared<DelayCalc>();
        if (auto done = Calculator(root, inputs, messages, *out).run(executor); !done)
            return std::unexpected(done.error());
        return out;
    }
}
