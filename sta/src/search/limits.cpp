#include "search/limits.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <unordered_map>

namespace sta::search
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::fall;
        using delaycalc::late;
        using delaycalc::rise;
        using graph::VertexId;
        using netlist::Index;

        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        bool is_set(double x) { return x == x; }
        bool applies(le::StaRiseFall set, int rf) { return set == le::StaRiseFall::BOTH || (set == le::StaRiseFall::RISE) == (rf == rise); }
        std::size_t at(LimitKind kind) { return static_cast<std::size_t>(kind); }

        LimitKind kind_of(le::StaDrvKind kind)
        {
            switch (kind)
            {
            case le::StaDrvKind::MAX_TRANSITION:
                return LimitKind::max_transition;
            case le::StaDrvKind::MAX_CAPACITANCE:
                return LimitKind::max_capacitance;
            case le::StaDrvKind::MIN_CAPACITANCE:
                return LimitKind::min_capacitance;
            case le::StaDrvKind::MAX_FANOUT:
                break;
            }
            return LimitKind::max_fanout;
        }

        // A library pin's own limits; transitions as in the library's tables.
        struct PinLimits
        {
            double max[limit_kinds] = {unset, unset, unset, unset};
            // By the library's default: bits of kinds.
            std::uint8_t defaults = 0;
            double fanout_load = 1;
        };

        // Where a pin is: on the way of a clock, or on data's.
        enum Use : int
        {
            clock_path = 0,
            data_path = 1,
        };

        // What the constraints set on one object. A later command replaces an
        // earlier one, for the cases it covers.
        struct Settings
        {
            double v[limit_kinds][2][2];
            Settings()
            {
                for (auto &kind : v)
                    for (auto &use : kind)
                        for (double &x : use)
                            x = unset;
            }
            void set(const le::StaDrvLimitData &d)
            {
                for (Use use : {clock_path, data_path})
                    for (int rf : {rise, fall})
                        if ((d.clock_path == d.data_path || (use == clock_path ? d.clock_path : d.data_path)) && applies(d.rf, rf))
                            v[at(kind_of(d.kind))][use][rf] = d.value;
            }
        };

        // The tightest limit seen so far, for one kind and transition.
        struct Tightest
        {
            LimitKind kind;
            double limit = unset;
            LimitSource source{};
            std::uint32_t on = netlist::none;

            void add(double value, LimitSource from, std::uint32_t object = netlist::none)
            {
                if (!is_set(value) || (is_set(limit) && (kind == LimitKind::min_capacitance ? value <= limit : value >= limit)))
                    return;
                limit = value;
                source = from;
                on = object;
            }
        };

        class Checker
        {
        public:
            Checker(const le::Root &root, const LimitInputs &in, util::MessageLog *messages)
                : root_(root), in_(in), data_(in.arrivals), network_(data_.clocks().network()), delays_(*data_.clocks().delays_ptr()), graph_(network_.graph()),
                  n_(graph_.netlist())
            {
                read_libraries();
                read_constraints(messages);
                read_driving_cells();
            }

            LimitChecks run(util::Executor *executor)
            {
                LimitChecks out;
                const std::size_t pins = n_.pins().size(), grain = 2048;
                out.limited.assign(pins, 0);
                out.ideal.assign(pins, 0);
                out.worst.fill(std::numeric_limits<double>::infinity());
                struct Part
                {
                    std::vector<LimitCheck> checks;
                    std::array<double, limit_kinds> worst;
                };
                std::vector<Part> parts((pins + grain - 1) / grain);
                const auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t k = begin; k < end; ++k)
                    {
                        parts[k].worst = out.worst;
                        for (std::size_t pin = k * grain; pin < std::min(pins, (k + 1) * grain); ++pin)
                            check(static_cast<Index>(pin), out.limited[pin], out.ideal[pin],
                                  [&](const LimitCheck &c)
                                  {
                                      double &worst = parts[k].worst[at(c.kind)];
                                      worst = std::min(worst, c.slack());
                                      if (in_.passing || c.slack() < 0)
                                          parts[k].checks.push_back(c);
                                  });
                    }
                };
                if (executor)
                    executor->parallel_for(parts.size(), 1, body);
                else
                    body(0, parts.size());
                std::size_t all = 0;
                for (const Part &p : parts)
                    all += p.checks.size();
                out.checks.reserve(all);
                for (Part &p : parts)
                {
                    out.checks.insert(out.checks.end(), p.checks.begin(), p.checks.end());
                    p.checks = {};
                    for (std::size_t k = 0; k < limit_kinds; ++k)
                        out.worst[k] = std::min(out.worst[k], p.worst[k]);
                }
                return out;
            }

        private:
            const le::Root &root_;
            const LimitInputs &in_;
            const Arrivals &data_;
            const ClockNetwork &network_;
            const delaycalc::DelayCalc &delays_;
            const graph::TimingGraph &graph_;
            const netlist::FlatNetlist &n_;

            std::unordered_map<const le::liberty::CompiledCell *, std::vector<PinLimits>> cells_;
            std::vector<const std::vector<PinLimits> *> leaves_[2];
            Settings design_;
            std::vector<Settings> clocks_;
            bool on_clocks_ = false;
            std::unordered_map<Index, Settings> on_pins_, on_cells_;
            // set_fanout_load and set_port_fanout_number.
            std::unordered_map<Index, double> fanout_loads_, fanout_numbers_;
            struct Driving
            {
                const PinLimits *limits;
                delaycalc::Thresholds thresholds;
            };
            std::unordered_map<Index, Driving> driving_;

            // The stricter of what the cells below and above ask for, in the cell's pin order.
            const std::vector<PinLimits> &limits_of(const delaycalc::InterpolatedCell &made)
            {
                const auto [found, added] = cells_.try_emplace(&made.cell());
                if (!added)
                    return found->second;
                std::vector<PinLimits> out = limits_of(made.below(), *made.place().below);
                const std::vector<PinLimits> &above = limits_of(made.above(), *made.place().above);
                for (std::size_t i = 0; i < out.size(); ++i)
                {
                    const PinLimits &other = above[static_cast<std::size_t>(made.above().pin(made.cell().pins[i].name))];
                    PinLimits &own = out[i];
                    for (std::size_t kind = 0; kind < limit_kinds; ++kind)
                    {
                        const bool least = static_cast<LimitKind>(kind) == LimitKind::min_capacitance;
                        if (is_set(other.max[kind]) && (!is_set(own.max[kind]) || (least ? other.max[kind] > own.max[kind] : other.max[kind] < own.max[kind])))
                        {
                            own.max[kind] = other.max[kind];
                            const auto bit = limit_bit(static_cast<LimitKind>(kind));
                            own.defaults = static_cast<decltype(own.defaults)>((own.defaults & ~bit) | (other.defaults & bit));
                        }
                    }
                    own.fanout_load = std::max(own.fanout_load, other.fanout_load);
                }
                return cells_[&made.cell()] = std::move(out);
            }

            const std::vector<PinLimits> &limits_of(const le::liberty::CompiledCell &cell, const le::liberty::CompiledLibrary &library)
            {
                const auto [found, added] = cells_.try_emplace(&cell);
                if (!added)
                    return found->second;
                const le::LibertyLibraryData &defaults = library.data();
                for (const le::liberty::CompiledPin &pin : cell.pins)
                {
                    PinLimits &p = found->second.emplace_back();
                    const auto set = [&](LimitKind kind, const std::optional<double> &own, const std::optional<double> &fallback)
                    {
                        // Liberty's defaults are for output pins.
                        const bool drives = pin.direction == le::LibertyPinDirection::OUTPUT || pin.direction == le::LibertyPinDirection::INOUT;
                        if (own)
                            p.max[at(kind)] = *own;
                        else if (fallback && drives)
                        {
                            p.max[at(kind)] = *fallback;
                            p.defaults |= limit_bit(kind);
                        }
                    };
                    set(LimitKind::max_transition, pin.max_transition, defaults.default_max_transition);
                    set(LimitKind::max_capacitance, pin.max_capacitance, defaults.default_max_capacitance);
                    set(LimitKind::max_fanout, pin.max_fanout, defaults.default_max_fanout);
                    const le::LibertyPinData *data = root_.get_liberty_pin(pin.id);
                    set(LimitKind::min_capacitance, data ? data->min_capacitance : std::nullopt, std::nullopt);
                    p.fanout_load = data && data->fanout_load ? *data->fanout_load : defaults.default_fanout_load.value_or(1.0);
                }
                return found->second;
            }

            void read_libraries()
            {
                for (int mm : {early, late})
                {
                    const graph::CornerBinding &binding = *in_.binding[mm];
                    leaves_[mm].assign(binding.cells.size(), nullptr);
                    for (std::size_t i = 0; i < binding.cells.size(); ++i)
                        if (binding.cells[i] && binding.libraries[i])
                        {
                            const delaycalc::InterpolatedCell *made = binding.interpolated ? binding.interpolated->find(binding.cells[i]) : nullptr;
                            leaves_[mm][i] = made ? &limits_of(*made) : &limits_of(*binding.cells[i], *binding.libraries[i]);
                        }
                }
            }

            const PinLimits *library_pin(int mm, const netlist::FlatPin &p) const
            {
                if (p.is_port() || !leaves_[mm][p.instance])
                    return nullptr;
                const le::liberty::CompiledCell *cell = in_.binding[mm]->cells[p.instance];
                const int index = cell == n_.instances()[p.instance].shape ? p.lib_pin : cell->pin(p.name);
                return index < 0 ? nullptr : &(*leaves_[mm][p.instance])[static_cast<std::size_t>(index)];
            }

            template <typename Get, typename Fn>
            void each(le::ChangeKlass klass, Get get, Fn fn) const
            {
                for (const sdc::CompiledConstraint *c : network_.sdc_ptr()->of(klass))
                    if (const auto *d = get(c->index, c->generation))
                        fn(*c, *d);
            }

            void read_constraints(util::MessageLog *messages)
            {
                clocks_.resize(network_.clocks().size());
                std::size_t lost = 0;
                each(le::ChangeKlass::StaDrvLimit, [&](auto i, auto g) { return root_.get_sta_drv_limit(le::StaDrvLimitId{i, g}); },
                     [&](const sdc::CompiledConstraint &c, const le::StaDrvLimitData &d)
                     {
                         lost += c.targets.unresolved;
                         if (c.targets.design)
                             design_.set(d);
                         for (const std::string &name : c.targets.clocks)
                             if (const int clock = network_.clock(name); clock >= 0)
                             {
                                 clocks_[static_cast<std::size_t>(clock)].set(d);
                                 on_clocks_ = true;
                             }
                         for (const Index pin : c.targets.pins)
                             on_pins_[pin].set(d);
                         for (const Index cell : c.targets.instances)
                             on_cells_[cell].set(d);
                     });
                if (lost && messages)
                    messages->report("STA-SRC-011", util::Severity::warning,
                                     std::format("{} set_max_transition, set_max_capacitance, set_min_capacitance or set_max_fanout command(s): some of their objects are "
                                                 "hierarchical, or no longer in the design, and get no limit",
                                                 lost));
                each(le::ChangeKlass::StaFanoutLoad, [&](auto i, auto g) { return root_.get_sta_fanout_load(le::StaFanoutLoadId{i, g}); },
                     [&](const sdc::CompiledConstraint &c, const le::StaFanoutLoadData &d)
                     {
                         for (const Index pin : c.targets.pins)
                             fanout_loads_[pin] = d.value;
                     });
                each(le::ChangeKlass::StaPortFanoutNumber, [&](auto i, auto g) { return root_.get_sta_port_fanout_number(le::StaPortFanoutNumberId{i, g}); },
                     [&](const sdc::CompiledConstraint &c, const le::StaPortFanoutNumberData &d)
                     {
                         for (const Index pin : c.targets.pins)
                             fanout_numbers_[pin] = d.value;
                     });
            }

            void read_driving_cells()
            {
                std::unordered_map<Index, const le::StaDrivingCellData *> last;
                each(le::ChangeKlass::StaDrivingCell, [&](auto i, auto g) { return root_.get_sta_driving_cell(le::StaDrivingCellId{i, g}); },
                     [&](const sdc::CompiledConstraint &c, const le::StaDrivingCellData &d)
                     {
                         if (d.min_max != le::StaMinMax::MIN)
                             for (const Index port : c.targets.pins)
                                 last[port] = &d;
                     });
                for (const auto &[port, d] : last)
                {
                    // A later set_drive or set_input_transition takes its place.
                    const delaycalc::PortDrive *drive = delays_.drive(port);
                    const bool drives = !d->clock.empty() || (drive && (drive->kind[late][rise] == delaycalc::DriveKind::driving_cell ||
                                                                        drive->kind[late][fall] == delaycalc::DriveKind::driving_cell));
                    if (d->no_design_rule || !drives)
                        continue;
                    if (const auto from = delaycalc::driving_pin(*d, in_.libraries))
                        driving_[port] = {&limits_of(*from->cell, *from->library)[static_cast<std::size_t>(from->pin)], delaycalc::Thresholds::of(from->library)};
                }
            }

            // A pin named by a set_max_... on its cell or itself.
            void add_objects(Tightest &t, Use use, int rf, Index pin, bool with_cell) const
            {
                if (const Index cell = n_.pins()[pin].instance; with_cell && cell != netlist::none)
                    if (const auto found = on_cells_.find(cell); found != on_cells_.end())
                        t.add(found->second.v[at(t.kind)][use][rf], LimitSource::cell, cell);
                if (const auto found = on_pins_.find(pin); found != on_pins_.end())
                    t.add(found->second.v[at(t.kind)][use][rf], LimitSource::pin, pin);
            }

            // The design's limits and those of the clocks that are here, or whose
            // data is.
            void add_shared(Tightest &t, Use use, int rf, VertexId v) const
            {
                t.add(design_.v[at(t.kind)][use][rf], LimitSource::design);
                if (!on_clocks_)
                    return;
                const auto add = [&](int clock)
                { t.add(clocks_[static_cast<std::size_t>(clock)].v[at(t.kind)][use][rf], LimitSource::clock, static_cast<std::uint32_t>(clock)); };
                if (use == clock_path)
                {
                    for (const ClockNetwork::At &here : network_.at(v))
                        if (network_.points(here.clock)[static_cast<std::size_t>(here.point)].clock_path)
                            add(here.clock);
                }
                else
                    for (const Arrival &a : data_.at(v))
                        if (const Tag tag = Arrivals::tag(a.tag); tag.clock >= 0)
                            add(tag.clock);
            }

            double fanout_load(Index pin) const
            {
                const netlist::FlatPin &p = n_.pins()[pin];
                if (p.is_port())
                {
                    if (const auto load = fanout_loads_.find(pin); load != fanout_loads_.end())
                        return load->second;
                    const auto number = fanout_numbers_.find(pin);
                    return number == fanout_numbers_.end() ? 1 : number->second;
                }
                const PinLimits *own = library_pin(late, p);
                return own ? own->fanout_load : 1;
            }

            // Calls found(check) for each limit of a pin.
            template <typename Fn>
            void check(Index pin, std::uint8_t &limited, std::uint8_t &ideal, Fn found) const
            {
                const netlist::FlatPin &p = n_.pins()[pin];
                if (p.net == netlist::none)
                    return;
                const VertexId v = graph_.vertex(pin, true), load_side = graph_.vertex(pin, false);
                Use use = data_path;
                bool computed = false;
                for (const VertexId side : {v, load_side})
                    for (const ClockNetwork::At &here : network_.at(side))
                        if (const ClockPoint &point = network_.points(here.clock)[static_cast<std::size_t>(here.point)]; point.clock_path)
                        {
                            use = clock_path;
                            computed = computed || point.propagated;
                        }
                if (delays_.ideal(p.net) || (use == clock_path && !computed))
                {
                    ideal = 1;
                    return;
                }
                const auto wanted = [&](LimitKind kind) { return (in_.kinds & limit_bit(kind)) != 0; };
                const auto give = [&](const std::optional<LimitCheck> &worst)
                {
                    if (!worst)
                        return;
                    limited |= limit_bit(worst->kind);
                    found(*worst);
                };
                const auto keep = [&](std::optional<LimitCheck> &worst, const Tightest &t, double actual, int rf)
                {
                    if (!is_set(t.limit))
                        return;
                    const LimitCheck c{.pin = pin, .kind = t.kind, .source = t.source, .rf = static_cast<std::int8_t>(rf), .on = t.on, .limit = t.limit, .actual = actual};
                    if (!worst || c.slack() < worst->slack())
                        worst = c;
                };
                const auto add_library = [&](Tightest &t, const PinLimits *limits, auto convert)
                {
                    if (limits)
                        t.add(convert(limits->max[at(t.kind)]), limits->defaults & limit_bit(t.kind) ? LimitSource::library_default : LimitSource::library);
                    if (const auto from = driving_.find(pin); p.is_port() && from != driving_.end())
                        t.add(convert(from->second.limits->max[at(t.kind)]), LimitSource::driving_cell);
                };
                const auto as_is = [](double x) { return x; };
                // A constant pin makes no transition.
                const ModeArcs &arcs = *network_.arcs_ptr();
                const auto switches = [&](VertexId side, int rf) { return !arcs.value(side) && arcs.makes(side, rf); };

                if (wanted(LimitKind::max_transition))
                {
                    const delaycalc::Thresholds &measure = delays_.transition_measure();
                    const auto from = driving_.find(pin);
                    const delaycalc::Thresholds &table = p.is_port() && from != driving_.end() ? from->second.thresholds : delays_.thresholds(late, p.instance);
                    std::optional<LimitCheck> worst;
                    for (const VertexId side : {v, load_side})
                        for (int rf : {rise, fall})
                        {
                            if (!switches(side, rf))
                                continue;
                            Tightest t{.kind = LimitKind::max_transition};
                            add_library(t, library_pin(late, p), [&](double x) { return measure.to_table(table.to_canonical(x, rf), rf); });
                            add_shared(t, use, rf, side);
                            add_objects(t, use, rf, pin, true);
                            keep(worst, t, measure.to_table(delays_.slew(side, late, rf), rf), rf);
                        }
                    give(worst);
                }

                // The rest are about what a driver drives.
                if (!graph_.vertices()[v].drives)
                    return;
                const auto net_limits = [&](Tightest &t, int rf)
                {
                    add_shared(t, use, rf, v);
                    add_objects(t, use, rf, pin, true);
                    // A limit on a port or pin that the net goes to is the net's.
                    if (!on_pins_.empty())
                        for (const Index other : n_.nets()[p.net].pins)
                            if (other != pin)
                                add_objects(t, use, rf, other, false);
                };
                for (const LimitKind kind : {LimitKind::max_capacitance, LimitKind::min_capacitance})
                {
                    if (!wanted(kind))
                        continue;
                    const int mm = kind == LimitKind::max_capacitance ? late : early;
                    std::optional<LimitCheck> worst;
                    for (int rf : {rise, fall})
                    {
                        if (!switches(v, rf))
                            continue;
                        Tightest t{.kind = kind};
                        add_library(t, library_pin(mm, p), as_is);
                        net_limits(t, rf);
                        keep(worst, t, delays_.load(v, mm, rf), rf);
                    }
                    give(worst);
                }
                if (wanted(LimitKind::max_fanout))
                {
                    Tightest t{.kind = LimitKind::max_fanout};
                    add_library(t, library_pin(late, p), as_is);
                    net_limits(t, rise);
                    if (!is_set(t.limit))
                        return;
                    double fanout = 0;
                    for (const Index other : n_.nets()[p.net].pins)
                        if (other != pin && n_.pins()[other].loads())
                            fanout += fanout_load(other);
                    std::optional<LimitCheck> worst;
                    keep(worst, t, fanout, -1);
                    give(worst);
                }
            }
        };
    }

    LimitChecks check_limits(const le::Root &root, const LimitInputs &in, util::Executor *executor, util::MessageLog *messages)
    {
        return Checker(root, in, messages).run(executor);
    }
}
