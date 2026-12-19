#include "sdc/compiled.hpp"

#include "incremental/change_tracker.hpp"

#include <algorithm>
#include <tuple>

namespace sta::sdc
{
    namespace
    {
        struct Resolver
        {
            const netlist::FlatNetlist *netlist;

            void pins(const std::vector<le::OccurrenceOf<le::PinId>> &refs, CompiledTargets &out) const
            {
                for (const auto &ref : refs)
                    add(netlist && ref.id.valid() ? netlist->pin(ref) : netlist::none, out.pins, out);
            }
            void ports(const std::vector<le::PortId> &refs, CompiledTargets &out) const
            {
                for (const le::PortId ref : refs)
                    add(netlist && ref.valid() ? netlist->port(ref) : netlist::none, out.pins, out);
            }
            void cells(const std::vector<le::OccurrenceOf<le::InstanceId>> &refs, CompiledTargets &out) const
            {
                for (const auto &ref : refs)
                    add(netlist && ref.id.valid() ? netlist->instance(ref) : netlist::none, out.instances, out);
            }
            void nets(const std::vector<le::OccurrenceOf<le::NetId>> &refs, CompiledTargets &out) const
            {
                for (const auto &ref : refs)
                    add(netlist && ref.id.valid() ? netlist->net(ref) : netlist::none, out.nets, out);
            }

            template <typename Data>
            CompiledTargets targets(const Data &d) const
            {
                CompiledTargets out;
                if constexpr (requires { d.clocks; })
                    out.clocks = d.clocks;
                if constexpr (requires { d.pins; })
                    pins(d.pins, out);
                if constexpr (requires { d.ports; })
                    ports(d.ports, out);
                if constexpr (requires { d.cells; })
                    cells(d.cells, out);
                if constexpr (requires { d.nets; })
                    nets(d.nets, out);
                if constexpr (requires { d.objects; })
                    out.design = std::ranges::find(d.objects, "[current_design]") != d.objects.end();
                std::ranges::sort(out.pins);
                std::ranges::sort(out.instances);
                std::ranges::sort(out.nets);
                return out;
            }

        private:
            static void add(netlist::Index index, std::vector<netlist::Index> &into, CompiledTargets &out)
            {
                if (index == netlist::none)
                    out.unresolved = true;
                else
                    into.push_back(index);
            }
        };

        auto key(const CompiledConstraint &c) { return std::tie(c.klass, c.sequence, c.targets, c.points); }
    }

    CompiledSdc CompiledSdc::compile(const le::Root &root, le::StaModeId mode, std::shared_ptr<const netlist::FlatNetlist> netlist)
    {
        CompiledSdc out;
        out.mode_ = mode;
        out.netlist_ = std::move(netlist);
#define STA_COMPILE_LIST(list, Klass)                                                                                            \
    for (const auto id : root.get_sta_mode_##list(mode))                                                                         \
        out.compile_object(root, le::ChangeKlass::Klass, id.index, id.generation);
        STA_COMPILE_LIST(clocks, StaClock)
        STA_COMPILE_LIST(clock_latencies, StaClockLatency)
        STA_COMPILE_LIST(clock_uncertainties, StaClockUncertainty)
        STA_COMPILE_LIST(clock_transitions, StaClockTransition)
        STA_COMPILE_LIST(propagated_clocks, StaPropagatedClock)
        STA_COMPILE_LIST(clock_groups, StaClockGroups)
        STA_COMPILE_LIST(clock_senses, StaClockSense)
        STA_COMPILE_LIST(ideal_networks, StaIdealNetwork)
        STA_COMPILE_LIST(ideal_latencies, StaIdealLatency)
        STA_COMPILE_LIST(ideal_transitions, StaIdealTransition)
        STA_COMPILE_LIST(clock_gating_checks, StaClockGatingCheck)
        STA_COMPILE_LIST(min_pulse_widths, StaMinPulseWidth)
        STA_COMPILE_LIST(max_time_borrows, StaMaxTimeBorrow)
        STA_COMPILE_LIST(clock_jitters, StaClockJitter)
        STA_COMPILE_LIST(io_delays, StaIoDelay)
        STA_COMPILE_LIST(port_loads, StaPortLoad)
        STA_COMPILE_LIST(driving_cells, StaDrivingCell)
        STA_COMPILE_LIST(drives, StaDrive)
        STA_COMPILE_LIST(input_transitions, StaInputTransition)
        STA_COMPILE_LIST(fanout_loads, StaFanoutLoad)
        STA_COMPILE_LIST(port_fanout_numbers, StaPortFanoutNumber)
        STA_COMPILE_LIST(resistances, StaResistance)
        STA_COMPILE_LIST(drv_limits, StaDrvLimit)
        STA_COMPILE_LIST(case_analyses, StaCaseAnalysis)
        STA_COMPILE_LIST(disabled_timings, StaDisableTiming)
        STA_COMPILE_LIST(data_checks, StaDataCheck)
        STA_COMPILE_LIST(derates, StaDerate)
        STA_COMPILE_LIST(exceptions, StaException)
        STA_COMPILE_LIST(path_groups, StaPathGroup)
        STA_COMPILE_LIST(operating_conditions, StaOperatingConditions)
        STA_COMPILE_LIST(wire_load_settings, StaWireLoadSetting)
        STA_COMPILE_LIST(voltages, StaVoltage)
        STA_COMPILE_LIST(voltage_areas, StaVoltageArea)
        STA_COMPILE_LIST(level_shifter_rules, StaLevelShifterRule)
        STA_COMPILE_LIST(design_limits, StaDesignLimit)
#undef STA_COMPILE_LIST
        out.compile_clocks(root);
        return out;
    }

    void CompiledSdc::compile_object(const le::Root &root, le::ChangeKlass klass, std::uint32_t index, std::uint32_t generation)
    {
        const auto at = std::pair{klass, index};
        constraints_.erase(at);
        const Resolver resolve{netlist_.get()};
        auto put = [&](const auto &d, CompiledTargets targets, std::vector<CompiledTargets> points = {}) {
            if (d.mode != mode_)
                return;
            constraints_[at] = CompiledConstraint{klass, index, generation, d.sequence, std::move(targets), std::move(points)};
        };
        switch (klass)
        {
#define STA_GENERIC(Klass, snake)                                                                                                \
    case le::ChangeKlass::Klass:                                                                                                 \
        if (const auto *d = root.get_sta_##snake(le::Klass##Id{index, generation}))                                              \
            put(*d, resolve.targets(*d));                                                                                        \
        return;
            STA_GENERIC(StaClockLatency, clock_latency)
            STA_GENERIC(StaClockUncertainty, clock_uncertainty)
            STA_GENERIC(StaClockTransition, clock_transition)
            STA_GENERIC(StaPropagatedClock, propagated_clock)
            STA_GENERIC(StaClockSense, clock_sense)
            STA_GENERIC(StaIdealNetwork, ideal_network)
            STA_GENERIC(StaIdealLatency, ideal_latency)
            STA_GENERIC(StaIdealTransition, ideal_transition)
            STA_GENERIC(StaClockGatingCheck, clock_gating_check)
            STA_GENERIC(StaMinPulseWidth, min_pulse_width)
            STA_GENERIC(StaMaxTimeBorrow, max_time_borrow)
            STA_GENERIC(StaClockJitter, clock_jitter)
            STA_GENERIC(StaIoDelay, io_delay)
            STA_GENERIC(StaPortLoad, port_load)
            STA_GENERIC(StaDrivingCell, driving_cell)
            STA_GENERIC(StaDrive, drive)
            STA_GENERIC(StaInputTransition, input_transition)
            STA_GENERIC(StaFanoutLoad, fanout_load)
            STA_GENERIC(StaPortFanoutNumber, port_fanout_number)
            STA_GENERIC(StaResistance, resistance)
            STA_GENERIC(StaDrvLimit, drv_limit)
            STA_GENERIC(StaCaseAnalysis, case_analysis)
            STA_GENERIC(StaDisableTiming, disable_timing)
            STA_GENERIC(StaDerate, derate)
            STA_GENERIC(StaOperatingConditions, operating_conditions)
            STA_GENERIC(StaWireLoadSetting, wire_load_setting)
            STA_GENERIC(StaVoltageArea, voltage_area)
#undef STA_GENERIC
#define STA_PLAIN(Klass, snake)                                                                                                  \
    case le::ChangeKlass::Klass:                                                                                                 \
        if (const auto *d = root.get_sta_##snake(le::Klass##Id{index, generation}))                                              \
            put(*d, CompiledTargets{});                                                                                          \
        return;
            STA_PLAIN(StaClockGroups, clock_groups)
            STA_PLAIN(StaPathGroup, path_group)
            STA_PLAIN(StaVoltage, voltage)
            STA_PLAIN(StaLevelShifterRule, level_shifter_rule)
            STA_PLAIN(StaDesignLimit, design_limit)
#undef STA_PLAIN
        case le::ChangeKlass::StaClock:
            if (const auto *d = root.get_sta_clock(le::StaClockId{index, generation}))
            {
                CompiledTargets t;
                resolve.pins(d->source_pins, t);
                resolve.ports(d->source_ports, t);
                std::ranges::sort(t.pins);
                put(*d, std::move(t));
            }
            return;
        case le::ChangeKlass::StaDataCheck:
            if (const auto *d = root.get_sta_data_check(le::StaDataCheckId{index, generation}))
            {
                CompiledTargets from, to;
                resolve.pins(d->from_pins, from);
                resolve.ports(d->from_ports, from);
                resolve.pins(d->to_pins, to);
                resolve.ports(d->to_ports, to);
                CompiledTargets clock;
                if (!d->clock.empty())
                    clock.clocks = {d->clock};
                put(*d, std::move(clock), {std::move(from), std::move(to)});
            }
            return;
        case le::ChangeKlass::StaException:
            if (const auto *d = root.get_sta_exception(le::StaExceptionId{index, generation}))
            {
                std::vector<const le::StaExceptionPointData *> points;
                for (const auto p : root.get_sta_exception_points(le::StaExceptionId{index, generation}))
                    if (const auto *point = root.get_sta_exception_point(p))
                        points.push_back(point);
                // from, throughs in order, to
                std::ranges::stable_sort(points, {}, [](const auto *p) {
                    return std::pair{p->role == le::StaPointRole::FROM ? 0 : p->role == le::StaPointRole::THROUGH ? 1 : 2, p->through_index};
                });
                std::vector<CompiledTargets> compiled;
                for (const auto *p : points)
                    compiled.push_back(resolve.targets(*p));
                put(*d, CompiledTargets{}, std::move(compiled));
            }
            return;
        default:
            return;
        }
    }

    void CompiledSdc::compile_clocks(const le::Root &root)
    {
        clocks_.clear();
        for (const auto id : root.get_sta_mode_clocks(mode_))
        {
            const le::StaClockData *d = root.get_sta_clock(id);
            const auto found = constraints_.find({le::ChangeKlass::StaClock, id.index});
            if (!d || found == constraints_.end())
                continue;
            clocks_.push_back({d->name, id, d->period, d->waveform, found->second.targets.pins, d->generated, d->master_clock});
        }
        std::ranges::stable_sort(clocks_, {}, [&](const CompiledClock &c) { return root.get_sta_clock(c.id)->sequence; });
    }

    void CompiledSdc::patch(const le::Root &root, std::span<const le::ChangeLogEntry> changes)
    {
        bool clocks = false;
        for (const le::ChangeLogEntry &change : changes)
        {
            if (change.klass == le::ChangeKlass::StaMode)
            {
                if (change.index == mode_.index)
                {
                    *this = compile(root, mode_, netlist_);
                    return;
                }
                continue;
            }
            if (change.klass == le::ChangeKlass::StaExceptionPoint)
            {
                // A point changes its exception.
                if (change.parent.klass == le::ChangeKlass::StaException)
                    compile_object(root, le::ChangeKlass::StaException, change.parent.index, change.parent.generation);
                continue;
            }
            if (!incremental::is_constraint_class(change.klass))
                continue;
            compile_object(root, change.klass, change.index, change.generation);
            clocks = clocks || change.klass == le::ChangeKlass::StaClock;
        }
        if (clocks)
            compile_clocks(root);
    }

    std::vector<const CompiledConstraint *> CompiledSdc::of(le::ChangeKlass klass) const
    {
        std::vector<const CompiledConstraint *> out;
        for (auto it = constraints_.lower_bound({klass, 0}); it != constraints_.end() && it->first.first == klass; ++it)
            out.push_back(&it->second);
        std::ranges::stable_sort(out, {}, [](const CompiledConstraint *c) { return c->sequence; });
        return out;
    }

    const CompiledClock *CompiledSdc::clock(std::string_view name) const
    {
        for (const CompiledClock &c : clocks_)
            if (c.name == name)
                return &c;
        return nullptr;
    }

    bool CompiledSdc::same_as(const CompiledSdc &other) const
    {
        if (clocks_ != other.clocks_ || constraints_.size() != other.constraints_.size())
            return false;
        std::vector<const CompiledConstraint *> a, b;
        for (const auto &[k, c] : constraints_)
            a.push_back(&c);
        for (const auto &[k, c] : other.constraints_)
            b.push_back(&c);
        auto less = [](const CompiledConstraint *x, const CompiledConstraint *y) { return key(*x) < key(*y); };
        std::ranges::sort(a, less);
        std::ranges::sort(b, less);
        for (std::size_t i = 0; i < a.size(); ++i)
            if (key(*a[i]) != key(*b[i]))
                return false;
        return true;
    }
}
