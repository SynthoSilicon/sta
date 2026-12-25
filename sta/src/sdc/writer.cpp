// sta_write_sdc (plan §5.4.7, STA-036). Each constraint class has a writer
// giving the command that makes that object again: the options its fields
// record, values in the mode's units, objects named with get_* from the top.

#include "sdc/writer.hpp"

#include "util/tcl_list.hpp"
#include "util/units.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace sta::sdc
{
    namespace
    {
        using Q = util::Quantity;
        using RF = le::StaRiseFall;

        class Writer
        {
        public:
            Writer(const le::Root &root, le::StaModeId mode, const TokenFn &token) : root_(root), mode_(mode), token_(token)
            {
                const le::StaModeData &m = *root.get_sta_mode(mode);
                scale_[static_cast<int>(Q::time)] = m.time_unit;
                scale_[static_cast<int>(Q::capacitance)] = m.capacitance_unit;
                scale_[static_cast<int>(Q::resistance)] = m.resistance_unit;
                scale_[static_cast<int>(Q::voltage)] = m.voltage_unit;
                scale_[static_cast<int>(Q::current)] = m.current_unit;
                scale_[static_cast<int>(Q::power)] = m.power_unit;
            }

            std::string run();

        private:
            const le::Root &root_;
            le::StaModeId mode_;
            const TokenFn &token_;
            double scale_[util::quantity_count]{};
            std::vector<std::pair<int, std::string>> lines_;

            void add(int sequence, std::string line) { lines_.emplace_back(sequence, std::move(line)); }

            static std::string number(double value)
            {
                std::string text = std::format("{:.12g}", value);
                return text == "-0" ? "0" : text;
            }
            std::string value(double si, Q q) const { return number(si / scale_[static_cast<int>(q)]); }

            static std::string quote(const std::string &text)
            {
                const std::string one[] = {text};
                return util::join_tcl_list(std::span<const std::string>(one));
            }

            static std::string list(const std::vector<std::string> &items) { return util::join_tcl_list(std::span<const std::string>(items)); }

            static std::string get(std::string_view command, const std::vector<std::string> &names)
            {
                return std::format("[{} {{{}}}]", command, list(names));
            }

            // The name SDC's get_* find. A token has a backslash before each '/' and
            // '\' that is part of an object's own name; names in SDC have none.
            std::string name(const le::ObjectId &id, const le::Occurrence &occurrence = {}) const
            {
                const std::string token = token_(id, occurrence);
                const std::size_t colon = token.find(':');
                std::string out;
                for (std::size_t i = colon == std::string::npos ? 0 : colon + 1; i < token.size(); ++i)
                {
                    if (token[i] == '\\' && i + 1 < token.size() && (token[i + 1] == '/' || token[i + 1] == '\\'))
                        ++i;
                    out += token[i];
                }
                return out;
            }

            template <typename T>
            std::vector<std::string> occurrence_names(const std::vector<le::OccurrenceOf<T>> &refs) const
            {
                std::vector<std::string> out;
                for (const auto &ref : refs)
                    if (ref.id.valid())
                        out.push_back(name(ref.id, ref.occurrence));
                return out;
            }

            std::vector<std::string> port_names(const std::vector<le::PortId> &ports) const
            {
                std::vector<std::string> out;
                for (const le::PortId port : ports)
                    if (port.valid())
                        out.push_back(name(port));
                return out;
            }

            // A constraint's objects as one SDC argument ("" for none).
            template <typename Data>
            std::string targets(const Data &d, bool with_clocks = true) const
            {
                std::vector<std::string> parts;
                if constexpr (requires { d.clocks; })
                    if (with_clocks && !d.clocks.empty())
                        parts.push_back(get("get_clocks", d.clocks));
                if constexpr (requires { d.ports; })
                    if (auto names = port_names(d.ports); !names.empty())
                        parts.push_back(get("get_ports", names));
                if constexpr (requires { d.pins; })
                    if (auto names = occurrence_names(d.pins); !names.empty())
                        parts.push_back(get("get_pins", names));
                if constexpr (requires { d.cells; })
                    if (auto names = occurrence_names(d.cells); !names.empty())
                        parts.push_back(get("get_cells", names));
                if constexpr (requires { d.nets; })
                    if (auto names = occurrence_names(d.nets); !names.empty())
                        parts.push_back(get("get_nets", names));
                if constexpr (requires { d.lib_cells; })
                    if (!d.lib_cells.empty())
                        parts.push_back(get("get_lib_cells", d.lib_cells));
                if constexpr (requires { d.lib_pins; })
                    if (!d.lib_pins.empty())
                        parts.push_back(get("get_lib_pins", d.lib_pins));
                if constexpr (requires { d.objects; })
                    if (std::ranges::find(d.objects, "[current_design]") != d.objects.end())
                        parts.insert(parts.begin(), "[current_design]");
                if (parts.empty())
                    return {};
                if (parts.size() == 1)
                    return parts.front();
                std::string out = "[concat";
                for (const std::string &p : parts)
                    out += " " + p;
                return out + "]";
            }

            template <typename Data>
            std::string space_targets(const Data &d, bool with_clocks = true) const
            {
                std::string t = targets(d, with_clocks);
                return t.empty() ? t : " " + t;
            }

            static std::string rf(RF value, std::string_view rise = " -rise", std::string_view fall = " -fall")
            {
                return std::string(value == RF::RISE ? rise : value == RF::FALL ? fall : "");
            }
            static std::string min_max(le::StaMinMax value)
            {
                return value == le::StaMinMax::MIN ? " -min" : value == le::StaMinMax::MAX ? " -max" : "";
            }
            static std::string setup_hold(le::StaSetupHold value)
            {
                return value == le::StaSetupHold::SETUP ? " -setup" : value == le::StaSetupHold::HOLD ? " -hold" : "";
            }
            static std::string early_late(le::StaEarlyLate value)
            {
                return value == le::StaEarlyLate::EARLY ? " -early" : value == le::StaEarlyLate::LATE ? " -late" : "";
            }
            static std::string flag(bool on, std::string_view text) { return on ? std::string(text) : std::string(); }
            static std::string clock_flag(const std::string &clock, std::string_view flag_name = " -clock")
            {
                return clock.empty() ? std::string() : std::format("{} {}", flag_name, get("get_clocks", {clock}));
            }

            template <typename List, typename Get, typename Emit>
            void each(List list, Get getter, Emit emit)
            {
                for (const auto id : list(root_, mode_))
                    if (const auto *d = getter(root_, id))
                        emit(*d);
            }

            void clocks();
            void io();
            void exceptions();
            void conditions();
            std::string points(le::StaExceptionId id) const;
        };

#define STA_EACH(list, snake, ...)                                                                                               \
    each([](const le::Root &r, le::StaModeId m) -> const auto & { return r.get_sta_mode_##list(m); },                            \
         [](const le::Root &r, auto id) { return r.get_sta_##snake(id); }, [&](const auto &d) __VA_ARGS__)

        void Writer::clocks()
        {
            STA_EACH(clocks, clock, {
                std::string sources;
                if (auto ports = port_names(d.source_ports); !ports.empty())
                    sources += " " + get("get_ports", ports);
                if (auto pins = occurrence_names(d.source_pins); !pins.empty())
                    sources += " " + get("get_pins", pins);
                if (!d.source_ports.empty() && !d.source_pins.empty())
                    sources = " [concat" + sources + "]";
                std::string common = flag(d.add, " -add") + (d.comment.empty() ? "" : " -comment " + quote(d.comment));
                if (!d.generated)
                {
                    std::vector<std::string> edges;
                    for (const double w : d.waveform)
                        edges.push_back(value(w, Q::time));
                    add(d.sequence, std::format("create_clock -name {} -period {} -waveform {{{}}}{}{}", quote(d.name), value(d.period, Q::time),
                                                list(edges), common, sources));
                    return;
                }
                std::string master;
                if (d.master_port.valid())
                    master = get("get_ports", {name(d.master_port)});
                else if (d.master_pin.id.valid())
                    master = get("get_pins", {name(d.master_pin.id, d.master_pin.occurrence)});
                else
                    master = quote(d.master_object);
                std::string options;
                if (d.divide_by)
                    options += std::format(" -divide_by {}", d.divide_by);
                if (d.multiply_by)
                    options += std::format(" -multiply_by {}", d.multiply_by);
                if (d.multiply_by && d.duty_cycle != 0)
                    options += " -duty_cycle " + number(d.duty_cycle);
                if (!d.edges.empty())
                {
                    std::vector<std::string> edges;
                    for (const int e : d.edges)
                        edges.push_back(std::to_string(e));
                    options += " -edges {" + list(edges) + "}";
                    if (!d.edge_shift.empty())
                    {
                        std::vector<std::string> shifts;
                        for (const double s : d.edge_shift)
                            shifts.push_back(value(s, Q::time));
                        options += " -edge_shift {" + list(shifts) + "}";
                    }
                }
                add(d.sequence, std::format("create_generated_clock -name {} -source {}{}{}{}{}{}{}{}", quote(d.name), master,
                                            clock_flag(d.master_clock, " -master_clock"), options, flag(d.invert, " -invert"),
                                            flag(d.preinvert, " -preinvert"), flag(d.combinational, " -combinational"), common, sources));
            });
            STA_EACH(clock_latencies, clock_latency, {
                std::string clock = d.for_clocks.empty() ? "" : " -clock " + get("get_clocks", d.for_clocks);
                add(d.sequence, std::format("set_clock_latency{}{}{}{}{}{} {}{}", flag(d.source_latency, " -source"), early_late(d.early_late),
                                            rf(d.rf), min_max(d.min_max), clock,
                                            d.dynamic != 0 ? " -dynamic " + value(d.dynamic, Q::time) : "", value(d.value, Q::time),
                                            space_targets(d)));
            });
            STA_EACH(clock_uncertainties, clock_uncertainty, {
                if (!d.from_clocks.empty())
                {
                    const std::string from = std::string(d.from_rf == RF::RISE ? "-rise_from" : d.from_rf == RF::FALL ? "-fall_from" : "-from");
                    const std::string to = std::string(d.to_rf == RF::RISE ? "-rise_to" : d.to_rf == RF::FALL ? "-fall_to" : "-to");
                    add(d.sequence, std::format("set_clock_uncertainty {} {} {} {}{}{} {}", from, get("get_clocks", d.from_clocks), to,
                                                get("get_clocks", d.to_clocks), setup_hold(d.setup_hold), rf(d.rf), value(d.value, Q::time)));
                }
                else
                    add(d.sequence, std::format("set_clock_uncertainty{}{} {}{}", setup_hold(d.setup_hold), rf(d.rf), value(d.value, Q::time),
                                                space_targets(d)));
            });
            STA_EACH(clock_transitions, clock_transition, {
                add(d.sequence,
                    std::format("set_clock_transition{}{} {}{}", rf(d.rf), min_max(d.min_max), value(d.value, Q::time), space_targets(d)));
            });
            STA_EACH(propagated_clocks, propagated_clock, { add(d.sequence, "set_propagated_clock" + space_targets(d)); });
            STA_EACH(clock_groups, clock_groups, {
                const char *kind = d.kind == le::StaClockGroupsKind::ASYNCHRONOUS          ? "-asynchronous"
                                   : d.kind == le::StaClockGroupsKind::LOGICALLY_EXCLUSIVE ? "-logically_exclusive"
                                                                                           : "-physically_exclusive";
                std::string groups;
                for (const std::string &group : d.groups)
                    if (auto names = util::split_tcl_list(group))
                        groups += " -group " + get("get_clocks", *names);
                add(d.sequence, std::format("set_clock_groups -name {} {}{}{}{}", quote(d.name), kind, flag(d.allow_paths, " -allow_paths"), groups,
                                            d.comment.empty() ? "" : " -comment " + quote(d.comment)));
            });
            STA_EACH(clock_senses, clock_sense, {
                std::string sense;
                switch (d.sense)
                {
                case le::StaClockSenseKind::POSITIVE:
                    sense = "-positive";
                    break;
                case le::StaClockSenseKind::NEGATIVE:
                    sense = "-negative";
                    break;
                case le::StaClockSenseKind::STOP_PROPAGATION:
                    sense = "-stop_propagation";
                    break;
                case le::StaClockSenseKind::RISE_TRIGGERED_HIGH_PULSE:
                    sense = "-pulse rise_triggered_high_pulse";
                    break;
                case le::StaClockSenseKind::RISE_TRIGGERED_LOW_PULSE:
                    sense = "-pulse rise_triggered_low_pulse";
                    break;
                case le::StaClockSenseKind::FALL_TRIGGERED_HIGH_PULSE:
                    sense = "-pulse fall_triggered_high_pulse";
                    break;
                case le::StaClockSenseKind::FALL_TRIGGERED_LOW_PULSE:
                    sense = "-pulse fall_triggered_low_pulse";
                    break;
                }
                add(d.sequence, std::format("set_sense -type {} {}{}{}", d.data ? "data" : "clock", sense,
                                            d.clocks.empty() ? "" : " -clocks " + get("get_clocks", d.clocks), space_targets(d, false)));
            });
            STA_EACH(ideal_networks, ideal_network, { add(d.sequence, "set_ideal_network" + flag(d.no_propagate, " -no_propagate") + space_targets(d)); });
            STA_EACH(ideal_latencies, ideal_latency, {
                add(d.sequence, std::format("set_ideal_latency{}{} {}{}", rf(d.rf), min_max(d.min_max), value(d.value, Q::time), space_targets(d)));
            });
            STA_EACH(ideal_transitions, ideal_transition, {
                add(d.sequence, std::format("set_ideal_transition{}{} {}{}", rf(d.rf), min_max(d.min_max), value(d.value, Q::time), space_targets(d)));
            });
            STA_EACH(clock_gating_checks, clock_gating_check, {
                add(d.sequence, std::format("set_clock_gating_check{}{}{}{}{}", d.setup ? " -setup " + value(*d.setup, Q::time) : "",
                                            d.hold ? " -hold " + value(*d.hold, Q::time) : "", rf(d.rf), d.active.empty() ? "" : " -" + d.active,
                                            space_targets(d)));
            });
            STA_EACH(min_pulse_widths, min_pulse_width, {
                add(d.sequence, std::format("set_min_pulse_width{} {}{}", d.level.empty() ? "" : " -" + d.level, value(d.value, Q::time), space_targets(d)));
            });
            STA_EACH(max_time_borrows, max_time_borrow,
                     { add(d.sequence, std::format("set_max_time_borrow {}{}", value(d.value, Q::time), space_targets(d))); });
            STA_EACH(clock_jitters, clock_jitter, {
                add(d.sequence, std::format("set_clock_jitter -clock {}{}{}", get("get_clocks", d.clocks), d.cycle ? " -cycle " + value(*d.cycle, Q::time) : "",
                                            d.duty_cycle ? " -duty_cycle " + value(*d.duty_cycle, Q::time) : ""));
            });
        }

        void Writer::io()
        {
            STA_EACH(io_delays, io_delay, {
                std::string reference;
                if (d.reference_pin.id.valid())
                    reference = " -reference_pin " + get("get_pins", {name(d.reference_pin.id, d.reference_pin.occurrence)});
                add(d.sequence, std::format("{}{}{}{}{}{}{}{}{}{} {}{}", d.output ? "set_output_delay" : "set_input_delay", clock_flag(d.clock),
                                            flag(d.clock_fall, " -clock_fall"), flag(d.level_sensitive, " -level_sensitive"), rf(d.rf),
                                            min_max(d.min_max), flag(d.add_delay, " -add_delay"),
                                            flag(d.network_latency_included, " -network_latency_included"),
                                            flag(d.source_latency_included, " -source_latency_included"), reference, value(d.value, Q::time),
                                            space_targets(d)));
            });
            STA_EACH(port_loads, port_load, {
                add(d.sequence, std::format("set_load{}{}{}{}{} {}{}", min_max(d.min_max), rf(d.rf), flag(d.pin_load, " -pin_load"),
                                            flag(d.wire_load, " -wire_load"), flag(d.subtract_pin_load, " -subtract_pin_load"),
                                            value(d.value, Q::capacitance), space_targets(d)));
            });
            STA_EACH(driving_cells, driving_cell, {
                add(d.sequence,
                    std::format("set_driving_cell -lib_cell {}{}{}{}{}{}{}{}{}{}{}{}{}", quote(d.lib_cell), d.library.empty() ? "" : " -library " + quote(d.library),
                                d.pin.empty() ? "" : " -pin " + quote(d.pin), d.from_pin.empty() ? "" : " -from_pin " + quote(d.from_pin),
                                d.input_transition_rise != 0 ? " -input_transition_rise " + value(d.input_transition_rise, Q::time) : "",
                                d.input_transition_fall != 0 ? " -input_transition_fall " + value(d.input_transition_fall, Q::time) : "",
                                flag(d.dont_scale, " -dont_scale"), flag(d.no_design_rule, " -no_design_rule"), clock_flag(d.clock),
                                flag(d.clock_fall, " -clock_fall"), rf(d.rf), min_max(d.min_max), space_targets(d)));
            });
            STA_EACH(drives, drive, {
                add(d.sequence, std::format("set_drive{}{} {}{}", rf(d.rf), min_max(d.min_max), value(d.value, Q::resistance), space_targets(d)));
            });
            STA_EACH(input_transitions, input_transition, {
                add(d.sequence, std::format("set_input_transition{}{}{}{} {}{}", rf(d.rf), min_max(d.min_max), clock_flag(d.clock),
                                            flag(d.clock_fall, " -clock_fall"), value(d.value, Q::time), space_targets(d)));
            });
            STA_EACH(fanout_loads, fanout_load, { add(d.sequence, std::format("set_fanout_load {}{}", number(d.value), space_targets(d))); });
            STA_EACH(port_fanout_numbers, port_fanout_number,
                     { add(d.sequence, std::format("set_port_fanout_number {}{}", d.value, space_targets(d))); });
            STA_EACH(resistances, resistance,
                     { add(d.sequence, std::format("set_resistance{} {}{}", min_max(d.min_max), value(d.value, Q::resistance), space_targets(d))); });
            STA_EACH(drv_limits, drv_limit, {
                const char *command = "set_max_fanout";
                std::string v = number(d.value);
                switch (d.kind)
                {
                case le::StaDrvKind::MAX_TRANSITION:
                    command = "set_max_transition";
                    v = value(d.value, Q::time);
                    break;
                case le::StaDrvKind::MAX_CAPACITANCE:
                    command = "set_max_capacitance";
                    v = value(d.value, Q::capacitance);
                    break;
                case le::StaDrvKind::MIN_CAPACITANCE:
                    command = "set_min_capacitance";
                    v = value(d.value, Q::capacitance);
                    break;
                case le::StaDrvKind::MAX_FANOUT:
                    break;
                }
                add(d.sequence, std::format("{}{}{}{} {}{}", command, flag(d.clock_path, " -clock_path"), flag(d.data_path, " -data_path"), rf(d.rf), v,
                                            space_targets(d)));
            });
            STA_EACH(case_analyses, case_analysis, {
                std::string command;
                switch (d.value)
                {
                case le::StaCaseValue::ZERO:
                    command = d.logic ? "set_logic_zero" : "set_case_analysis 0";
                    break;
                case le::StaCaseValue::ONE:
                    command = d.logic ? "set_logic_one" : "set_case_analysis 1";
                    break;
                case le::StaCaseValue::RISING:
                    command = "set_case_analysis rising";
                    break;
                case le::StaCaseValue::FALLING:
                    command = "set_case_analysis falling";
                    break;
                case le::StaCaseValue::DONT_CARE:
                    command = "set_logic_dc";
                    break;
                }
                add(d.sequence, command + space_targets(d));
            });
            STA_EACH(disabled_timings, disable_timing, {
                add(d.sequence, std::format("set_disable_timing{}{}{}", d.from_pin.empty() ? "" : " -from " + quote(d.from_pin),
                                            d.to_pin.empty() ? "" : " -to " + quote(d.to_pin), space_targets(d)));
            });
            STA_EACH(data_checks, data_check, {
                auto side = [&](const auto &pins, const auto &ports) {
                    struct Side
                    {
                        std::vector<le::OccurrenceOf<le::PinId>> pins;
                        std::vector<le::PortId> ports;
                    } s{pins, ports};
                    return targets(s);
                };
                const std::string from = std::string(d.from_rf == RF::RISE ? "-rise_from" : d.from_rf == RF::FALL ? "-fall_from" : "-from");
                const std::string to = std::string(d.to_rf == RF::RISE ? "-rise_to" : d.to_rf == RF::FALL ? "-fall_to" : "-to");
                add(d.sequence, std::format("set_data_check {} {} {} {}{}{} {}", from, side(d.from_pins, d.from_ports), to, side(d.to_pins, d.to_ports),
                                            setup_hold(d.setup_hold), clock_flag(d.clock), value(d.value, Q::time)));
            });
            STA_EACH(derates, derate, {
                // Its objects are gone: without any it would be the design's.
                const auto gone = [&](const auto &refs) { return std::ranges::all_of(occurrence_names(refs), &std::string::empty); };
                if (!d.objects.empty() && std::ranges::find(d.objects, "[current_design]") == d.objects.end() && d.lib_cells.empty() && gone(d.cells) &&
                    gone(d.nets) && gone(d.pins))
                    return;
                add(d.sequence,
                    std::format("set_timing_derate{}{}{}{}{}{}{}{}{}{}{}{}{}{}{}{} {}{}", early_late(d.early_late), rf(d.rf), flag(d.cell_delay, " -cell_delay"),
                                flag(d.net_delay, " -net_delay"), flag(d.cell_check, " -cell_check"), flag(d.clock, " -clock"), flag(d.data, " -data"),
                                flag(d.static_delay, " -static"), flag(d.dynamic_delay, " -dynamic"), flag(d.increment, " -increment"),
                                flag(d.min_period, " -min_period"), flag(d.min_pulse_width, " -min_pulse_width"),
                                flag(d.aocvm_guardband, " -aocvm_guardband"), flag(d.pocvm_guardband, " -pocvm_guardband"),
                                flag(d.pocvm_coefficient_scale_factor, " -pocvm_coefficient_scale_factor"),
                                flag(d.pocvm_subtract_sigma_factor_from_nominal, " -pocvm_subtract_sigma_factor_from_nominal"), number(d.value),
                                space_targets(d)));
            });
        }

        std::string Writer::points(le::StaExceptionId id) const
        {
            std::vector<const le::StaExceptionPointData *> from, through, to;
            for (const auto point : root_.get_sta_exception_points(id))
                if (const auto *p = root_.get_sta_exception_point(point))
                    (p->role == le::StaPointRole::FROM ? from : p->role == le::StaPointRole::TO ? to : through).push_back(p);
            std::ranges::stable_sort(through, {}, [](const auto *p) { return p->through_index; });
            std::string out;
            auto put = [&](const std::vector<const le::StaExceptionPointData *> &set, std::string_view both, std::string_view rise, std::string_view fall) {
                for (const auto *p : set)
                    if (std::string t = targets(*p); !t.empty())
                        out += std::format(" {} {}", p->rf == RF::RISE ? rise : p->rf == RF::FALL ? fall : both, t);
            };
            put(from, "-from", "-rise_from", "-fall_from");
            put(through, "-through", "-rise_through", "-fall_through");
            put(to, "-to", "-rise_to", "-fall_to");
            return out;
        }

        void Writer::exceptions()
        {
            for (const auto id : root_.get_sta_mode_exceptions(mode_))
            {
                const le::StaExceptionData *d = root_.get_sta_exception(id);
                if (!d)
                    continue;
                const std::string tail = (d->comment.empty() ? "" : " -comment " + quote(d->comment)) + points(id);
                switch (d->kind)
                {
                case le::StaExceptionKind::FALSE_PATH:
                    add(d->sequence, "set_false_path" + setup_hold(d->setup_hold) + rf(d->rf) + tail);
                    break;
                case le::StaExceptionKind::MULTICYCLE:
                    add(d->sequence, std::format("set_multicycle_path{}{}{}{}{} {}", setup_hold(d->setup_hold), flag(d->start, " -start"), flag(d->end, " -end"),
                                                 rf(d->rf), tail, d->multiplier));
                    break;
                case le::StaExceptionKind::MAX_DELAY:
                case le::StaExceptionKind::MIN_DELAY:
                    add(d->sequence, std::format("{}{}{}{}{} {}", d->kind == le::StaExceptionKind::MAX_DELAY ? "set_max_delay" : "set_min_delay", rf(d->rf),
                                                 flag(d->ignore_clock_latency, " -ignore_clock_latency"), flag(d->probe, " -probe"), tail,
                                                 value(d->value, Q::time)));
                    break;
                case le::StaExceptionKind::GROUP_PATH:
                {
                    std::string group = " -default";
                    if (!d->default_group)
                    {
                        group = " -name " + quote(d->group);
                        for (const auto g : root_.get_sta_mode_path_groups(mode_))
                            if (const auto *pg = root_.get_sta_path_group(g); pg && pg->name == d->group)
                                if (pg->weight != 1.0)
                                    group += " -weight " + number(pg->weight);
                    }
                    add(d->sequence, "group_path" + group + (d->comment.empty() ? "" : " -comment " + quote(d->comment)) + points(id));
                    break;
                }
                }
            }
        }

        void Writer::conditions()
        {
            STA_EACH(operating_conditions, operating_conditions, {
                std::string type;
                switch (d.analysis_type)
                {
                case le::StaAnalysisType::NONE:
                    break;
                case le::StaAnalysisType::SINGLE:
                    type = " -analysis_type single";
                    break;
                case le::StaAnalysisType::BC_WC:
                    type = " -analysis_type bc_wc";
                    break;
                case le::StaAnalysisType::ON_CHIP_VARIATION:
                    type = " -analysis_type on_chip_variation";
                    break;
                }
                auto opt = [](std::string_view f, const std::string &v) { return v.empty() ? std::string() : std::format(" {} {}", f, quote(v)); };
                std::string cells = targets(d);
                add(d.sequence, std::format("set_operating_conditions{}{}{}{}{}{}{}{}", type, opt("-library", d.library), opt("-max", d.max_condition),
                                            opt("-min", d.min_condition), opt("-max_library", d.max_library), opt("-min_library", d.min_library),
                                            cells.empty() ? "" : " -object_list " + cells, d.condition.empty() ? "" : " " + quote(d.condition)));
            });
            STA_EACH(wire_load_settings, wire_load_setting, {
                const bool design = d.objects == std::vector<std::string>{"[current_design]"};
                const std::string objects = design ? std::string() : space_targets(d);
                switch (d.kind)
                {
                case le::StaWireLoadKind::MODEL:
                    add(d.sequence, std::format("set_wire_load_model -name {}{}{}{}", quote(d.name), d.library.empty() ? "" : " -library " + quote(d.library),
                                                min_max(d.min_max), objects));
                    break;
                case le::StaWireLoadKind::SELECTION_GROUP:
                    add(d.sequence, std::format("set_wire_load_selection_group{}{} {}{}", d.library.empty() ? "" : " -library " + quote(d.library),
                                                min_max(d.min_max), quote(d.name), objects));
                    break;
                case le::StaWireLoadKind::MODE:
                    add(d.sequence, std::string("set_wire_load_mode ") +
                                        (d.wire_load_mode == le::StaWireLoadMode::TOP        ? "top"
                                         : d.wire_load_mode == le::StaWireLoadMode::ENCLOSED ? "enclosed"
                                                                                             : "segmented"));
                    break;
                case le::StaWireLoadKind::MIN_BLOCK_SIZE:
                    add(d.sequence, "set_wire_load_min_block_size " + number(d.block_size));
                    break;
                }
            });
            STA_EACH(voltages, voltage, {
                add(d.sequence, std::format("set_voltage {}{}{}", value(d.value, Q::voltage), d.min_value ? " -min " + value(*d.min_value, Q::voltage) : "",
                                            d.supplies.empty() ? "" : " -object_list {" + list(d.supplies) + "}"));
            });
            STA_EACH(voltage_areas, voltage_area, {
                std::vector<std::string> xy;
                for (const double c : d.coordinates)
                    xy.push_back(number(c));
                add(d.sequence, std::format("create_voltage_area -name {}{}{}{}{}", quote(d.name), xy.empty() ? "" : " -coordinate {" + list(xy) + "}",
                                            d.guard_band_x != 0 ? " -guard_band_x " + number(d.guard_band_x) : "",
                                            d.guard_band_y != 0 ? " -guard_band_y " + number(d.guard_band_y) : "", space_targets(d)));
            });
            STA_EACH(level_shifter_rules, level_shifter_rule, {
                add(d.sequence, std::string("set_level_shifter_strategy -rule ") +
                                    (d.rule == le::StaLevelShifterRuleKind::ALL           ? "all"
                                     : d.rule == le::StaLevelShifterRuleKind::LOW_TO_HIGH ? "low_to_high"
                                                                                          : "high_to_low"));
                add(d.sequence,
                    std::format("set_level_shifter_threshold -voltage {} -percent {}", value(d.threshold_voltage, Q::voltage), number(d.threshold_percent)));
            });
            STA_EACH(design_limits, design_limit, {
                switch (d.kind)
                {
                case le::StaDesignLimitKind::MAX_DYNAMIC_POWER:
                    add(d.sequence, "set_max_dynamic_power " + value(d.value, Q::power));
                    break;
                case le::StaDesignLimitKind::MAX_LEAKAGE_POWER:
                    add(d.sequence, "set_max_leakage_power " + value(d.value, Q::power));
                    break;
                case le::StaDesignLimitKind::MAX_AREA:
                    add(d.sequence, "set_max_area " + number(d.value));
                    break;
                }
            });
        }

#undef STA_EACH

        std::string Writer::run()
        {
            clocks();
            io();
            exceptions();
            conditions();
            std::ranges::stable_sort(lines_, {}, [](const auto &line) { return line.first; });
            std::string out = "set sdc_version 2.2\n";
            out += std::format("set_units -time {} -capacitance {} -resistance {} -voltage {} -current {} -power {}\n",
                               util::format_unit(scale_[static_cast<int>(Q::time)], Q::time),
                               util::format_unit(scale_[static_cast<int>(Q::capacitance)], Q::capacitance),
                               util::format_unit(scale_[static_cast<int>(Q::resistance)], Q::resistance),
                               util::format_unit(scale_[static_cast<int>(Q::voltage)], Q::voltage),
                               util::format_unit(scale_[static_cast<int>(Q::current)], Q::current),
                               util::format_unit(scale_[static_cast<int>(Q::power)], Q::power));
            for (const auto &[sequence, line] : lines_)
                out += line + "\n";
            return out;
        }
    }

    std::string write_sdc(const le::Root &root, le::StaModeId mode, const TokenFn &token)
    {
        Writer writer(root, mode, token);
        return writer.run();
    }
}
