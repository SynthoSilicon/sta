// SDC's clock commands (plan §5.4.5, STA-032): each makes or replaces
// constraint objects of the clock classes (schema_ext.py _clock_classes).
// What they mean for timing is STA-060/062/065's; what they record, and the
// inconsistencies they refuse, are here and in model/constraints.cpp.

#include "model/analysis.hpp"
#include "model/constraints.hpp"
#include "sdc/command_table.hpp"
#include "sdc/constraint_util.hpp"
#include "sdc/objects.hpp"
#include "sdc/waveform.hpp"
#include "search/clock_network.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <charconv>
#include <format>

namespace sta::sdc
{
    namespace
    {
        using K = ObjectKind;
    }

    namespace
    {
        bool shares_source(const le::StaClockData &a, const le::StaClockData &b)
        {
            for (const auto &pin : a.source_pins)
                if (std::ranges::find(b.source_pins, pin) != b.source_pins.end())
                    return true;
            for (le::PortId port : a.source_ports)
                if (std::ranges::find(b.source_ports, port) != b.source_ports.end())
                    return true;
            return false;
        }

        // A clock of the same name is redefined; without -add, so is any
        // clock on the same sources.
        Result<void> replace_clocks(SdcContext &context, const le::StaClockData &clock)
        {
            const auto listed = context.root().get_sta_mode_clocks(context.mode());
            const std::vector ids(listed.begin(), listed.end());
            for (le::StaClockId id : ids)
            {
                const le::StaClockData *old = context.root().get_sta_clock(id);
                if (!old)
                    continue;
                const bool same_name = old->name == clock.name;
                if (!same_name && (clock.add || !shares_source(*old, clock)))
                    continue;
                context.report("STA-SDC-034", same_name ? util::Severity::info : util::Severity::warning,
                               same_name ? std::format("clock {} redefined", clock.name)
                                         : std::format("clock {} replaces clock {} on the same source (-add keeps both)", clock.name, old->name));
                if (auto deleted = context.view().delete_sta_clock(id); !deleted)
                    return refused(deleted.error());
            }
            return {};
        }

        bool on_master_pin(const le::StaClockData &generated, const le::StaClockData &other)
        {
            return (generated.master_pin.id.valid() && std::ranges::find(other.source_pins, generated.master_pin) != other.source_pins.end()) ||
                   (generated.master_port.valid() && std::ranges::find(other.source_ports, generated.master_port) != other.source_ports.end());
        }

        // Without -add a clock replaces those on the same source. For
        // generated clocks of different masters that is nearly always a missing -add,
        // and one would be lost: an error. So is a master that can't be told
        // yet, unless both take whatever reaches the same -source pin.
        Result<void> check_masters(const SdcContext &context, const le::StaClockData &clock)
        {
            if (clock.add)
                return {};
            // Redefining a clock isn't adding a second one: an SDC file with -add
            // clocks can be read again, which makes them all anew.
            for (le::StaClockId id : context.root().get_sta_mode_clocks(context.mode()))
                if (const le::StaClockData &old = *context.root().get_sta_clock(id); old.name == clock.name && shares_source(old, clock))
                    return {};
            std::shared_ptr<const search::ClockNetwork> network; // built only when a master isn't named
            auto master_of = [&](const le::StaClockData &c, bool made) -> std::string
            {
                if (!c.master_clock.empty())
                    return c.master_clock;
                if (!network)
                    network = clock_network(context);
                if (!network)
                    return {};
                const auto &clocks = network->clocks();
                if (made)
                {
                    const int i = network->clock(c.name);
                    const int m = i < 0 ? -1 : clocks[static_cast<std::size_t>(i)].master;
                    return m < 0 ? std::string() : clocks[static_cast<std::size_t>(m)].name;
                }
                const netlist::FlatNetlist &n = network->graph().netlist();
                const netlist::Index pin = c.master_pin.id.valid() ? n.pin(c.master_pin) : c.master_port.valid() ? n.port(c.master_port) : netlist::none;
                std::string found;
                if (pin != netlist::none)
                    for (const auto &at : network->at(network->graph().vertex(pin, true)))
                        if (const std::string &name = clocks[static_cast<std::size_t>(at.clock)].name; name != c.name)
                        {
                            if (!found.empty())
                                return {}; // more than one
                            found = name;
                        }
                return found;
            };
            for (le::StaClockId id : context.root().get_sta_mode_clocks(context.mode()))
            {
                const le::StaClockData &old = *context.root().get_sta_clock(id);
                if (!old.generated || old.name == clock.name || !shares_source(old, clock))
                    continue;
                if (old.master_clock.empty() && clock.master_clock.empty() && old.master_pin == clock.master_pin && old.master_port == clock.master_port)
                    continue;
                const std::string before = master_of(old, true), now = master_of(clock, false);
                if (!before.empty() && before == now)
                    continue;
                auto said = [](const std::string &master) { return master.empty() ? std::string("not known yet") : master; };
                return fail("STA-SDC-057",
                            std::format("create_generated_clock: {} would replace generated clock {} on the same source, but their masters aren't the same clock "
                                        "({}: {}; {}: {}). To keep both, use -add with -master_clock; to replace it, use old_undo_generated_clock {} first",
                                        clock.name, old.name, clock.name, said(now), old.name, said(before), old.name));
            }
            return {};
        }

        Result<std::string> make_clock(SdcContext &context, le::StaClockData &clock)
        {
            if (auto replaced = replace_clocks(context, clock); !replaced)
                return std::unexpected(replaced.error());
            if (auto stamped = stamp(context, clock); !stamped)
                return std::unexpected(stamped.error());
            if (auto made = context.view().create_sta_clock(clock); !made)
                return refused(made.error());
            return std::string();
        }

        Result<std::string> create_clock(const ParsedArgs &args, SdcContext &context)
        {
            auto sources = take(context, args, "sources", {K::pin, K::port});
            if (!sources)
                return std::unexpected(sources.error());
            const Targets t = targets(context, *sources);
            le::StaClockData clock{};
            clock.name = args.text("-name");
            if (clock.name.empty())
            {
                if (t.objects.empty())
                    return fail("STA-SDC-033", "create_clock: a virtual clock (no sources) needs -name");
                clock.name = t.objects.front();
            }
            clock.period = args.number("-period");
            if (args.has("-waveform"))
            {
                auto waveform = times(context, args.list("-waveform"), "create_clock -waveform");
                if (!waveform)
                    return std::unexpected(waveform.error());
                clock.waveform = std::move(*waveform);
            }
            else
                clock.waveform = {0.0, clock.period / 2};
            clock.source_pins = t.pins;
            clock.source_ports = t.ports;
            clock.source_objects = t.objects;
            clock.add = args.has("-add");
            clock.comment = args.text("-comment");
            return make_clock(context, clock);
        }

        Result<std::string> create_generated_clock(const ParsedArgs &args, SdcContext &context)
        {
            auto sources = take(context, args, "sources", {K::pin, K::port});
            if (!sources)
                return std::unexpected(sources.error());
            auto master = take(context, args, "-source", {K::pin, K::port});
            if (!master)
                return std::unexpected(master.error());
            if (master->size() != 1)
                return fail("STA-SDC-032", "create_generated_clock: -source takes one pin or port");
            const Targets t = targets(context, *sources);
            const Targets m = targets(context, *master);
            le::StaClockData clock{};
            clock.generated = true;
            clock.name = args.text("-name");
            if (clock.name.empty())
                clock.name = t.objects.front();
            clock.source_pins = t.pins;
            clock.source_ports = t.ports;
            clock.source_objects = t.objects;
            if (!m.pins.empty())
                clock.master_pin = m.pins.front();
            if (!m.ports.empty())
                clock.master_port = m.ports.front();
            clock.master_object = m.objects.front();
            auto master_clock = clock_names(context, args, "-master_clock");
            if (!master_clock)
                return std::unexpected(master_clock.error());
            if (master_clock->size() > 1)
                return fail("STA-SDC-032", "create_generated_clock: -master_clock takes one clock");
            if (!master_clock->empty())
                clock.master_clock = master_clock->front();
            clock.divide_by = static_cast<int>(args.integer("-divide_by"));
            clock.multiply_by = static_cast<int>(args.integer("-multiply_by"));
            clock.duty_cycle = args.number("-duty_cycle");
            for (const std::string &word : args.list("-edges"))
            {
                int edge = 0;
                auto [end, ec] = std::from_chars(word.data(), word.data() + word.size(), edge);
                if (ec != std::errc() || end != word.data() + word.size())
                    return fail("STA-SDC-005", std::format("create_generated_clock -edges: '{}' isn't an integer", word));
                clock.edges.push_back(edge);
            }
            auto shifts = times(context, args.list("-edge_shift"), "create_generated_clock -edge_shift");
            if (!shifts)
                return std::unexpected(shifts.error());
            clock.edge_shift = std::move(*shifts);
            clock.invert = args.has("-invert");
            clock.preinvert = args.has("-preinvert");
            clock.combinational = args.has("-combinational");
            clock.add = args.has("-add");
            clock.comment = args.text("-comment");
            if (clock.divide_by == 0 && clock.multiply_by == 0 && clock.edges.empty())
                return fail("STA-SDC-031", "create_generated_clock: give one of -divide_by, -multiply_by and -edges");
            if (args.has("-edge_shift") && !args.has("-edges"))
                return fail("STA-SDC-031", "create_generated_clock: -edge_shift needs -edges");
            if (args.has("-duty_cycle") && !args.has("-multiply_by"))
                return fail("STA-SDC-031", "create_generated_clock: -duty_cycle needs -multiply_by");

            // The master: -master_clock, else the clock defined on the master
            // pin. None is known yet when it is made later, or reaches the pin
            // through cells: clock propagation finds it (and reports
            // STA-SRC-003 for several).
            const le::StaClockData *source = nullptr;
            std::string several;
            for (le::StaClockId id : context.root().get_sta_mode_clocks(context.mode()))
            {
                const le::StaClockData &other = *context.root().get_sta_clock(id);
                if (other.name == clock.name || !(clock.master_clock.empty() ? on_master_pin(clock, other) : other.name == clock.master_clock))
                    continue; // the clock of the same name is about to go
                several += (source ? ", " : "") + other.name;
                if (source)
                    continue;
                source = &other;
            }
            if (source && several != source->name)
                return fail("STA-SDC-056", std::format("create_generated_clock: {} has several possible masters on its -source pin {} ({}). Choose one with "
                                                       "-master_clock",
                                                       clock.name, clock.master_object, several));
            if (auto checked = check_masters(context, clock); !checked)
                return std::unexpected(checked.error());
            // Left unset (0, empty) when the master isn't known yet.
            if (source)
                derive_waveform(clock, source->period, source->waveform);
            return make_clock(context, clock);
        }

        Result<std::string> set_clock_latency(const ParsedArgs &args, SdcContext &context)
        {
            if ((args.has("-early") || args.has("-late")) && !args.has("-source"))
                return fail("STA-SDC-035", "set_clock_latency: -early and -late need -source");
            auto refs = take(context, args, "objects", {K::clock, K::pin, K::port});
            if (!refs)
                return std::unexpected(refs.error());
            auto for_clocks = clock_names(context, args, "-clock");
            if (!for_clocks)
                return std::unexpected(for_clocks.error());
            le::StaClockLatencyData d{};
            set_targets(d, targets(context, *refs));
            d.value = args.number("delay");
            d.rf = rise_fall(args);
            d.min_max = min_max(args);
            d.source_latency = args.has("-source");
            d.early_late = args.has("-early") == args.has("-late") ? le::StaEarlyLate::BOTH
                           : args.has("-early")                    ? le::StaEarlyLate::EARLY
                                                                   : le::StaEarlyLate::LATE;
            d.dynamic = args.number("-dynamic");
            d.for_clocks = *for_clocks;
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaClockLatencyData &a, const le::StaClockLatencyData &b) {
                return same_targets(a, b) && a.rf == b.rf && a.min_max == b.min_max && a.source_latency == b.source_latency && a.early_late == b.early_late &&
                       a.for_clocks == b.for_clocks;
            };
            return STA_PUT(clock_latency, clock_latencies, d, same);
        }

        Result<std::string> set_clock_uncertainty(const ParsedArgs &args, SdcContext &context)
        {
            le::StaClockUncertaintyData d{};
            auto from = [&](std::string_view all, std::string_view rise, std::string_view fall, le::StaRiseFall &rf) -> Result<std::vector<std::string>> {
                std::string_view flag = args.has(all) ? all : args.has(rise) ? rise : args.has(fall) ? fall : std::string_view();
                rf = flag == rise ? le::StaRiseFall::RISE : flag == fall ? le::StaRiseFall::FALL : le::StaRiseFall::BOTH;
                if (flag.empty())
                    return std::vector<std::string>{};
                return clock_names(context, args, flag);
            };
            auto from_clocks = from("-from", "-rise_from", "-fall_from", d.from_rf);
            if (!from_clocks)
                return std::unexpected(from_clocks.error());
            auto to_clocks = from("-to", "-rise_to", "-fall_to", d.to_rf);
            if (!to_clocks)
                return std::unexpected(to_clocks.error());
            const bool inter = args.has("-from") || args.has("-rise_from") || args.has("-fall_from") || args.has("-to") || args.has("-rise_to") ||
                               args.has("-fall_to");
            if (inter && (from_clocks->empty() || to_clocks->empty()))
                return fail("STA-SDC-036", "set_clock_uncertainty: the inter-clock form needs both a -from and a -to clock");
            if (inter && args.has("objects"))
                return fail("STA-SDC-036", "set_clock_uncertainty: give objects or -from/-to, not both");
            if (!inter && !args.has("objects"))
                return fail("STA-SDC-036", "set_clock_uncertainty: give clocks or pins, or -from and -to clocks");
            auto refs = take(context, args, "objects", {K::clock, K::pin, K::port});
            if (!refs)
                return std::unexpected(refs.error());
            set_targets(d, targets(context, *refs));
            d.from_clocks = *from_clocks;
            d.to_clocks = *to_clocks;
            d.value = args.number("uncertainty");
            d.setup_hold = args.has("-setup") == args.has("-hold") ? le::StaSetupHold::BOTH
                           : args.has("-setup")                    ? le::StaSetupHold::SETUP
                                                                   : le::StaSetupHold::HOLD;
            d.rf = rise_fall(args);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaClockUncertaintyData &a, const le::StaClockUncertaintyData &b) {
                return same_targets(a, b) && a.from_clocks == b.from_clocks && a.to_clocks == b.to_clocks && a.from_rf == b.from_rf &&
                       a.to_rf == b.to_rf && a.setup_hold == b.setup_hold && a.rf == b.rf;
            };
            return STA_PUT(clock_uncertainty, clock_uncertainties, d, same);
        }

        Result<std::string> set_clock_transition(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "clocks", {K::clock});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaClockTransitionData d{};
            set_targets(d, targets(context, *refs));
            d.value = args.number("transition");
            d.rf = rise_fall(args);
            d.min_max = min_max(args);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaClockTransitionData &a, const le::StaClockTransitionData &b) {
                return same_targets(a, b) && a.rf == b.rf && a.min_max == b.min_max;
            };
            return STA_PUT(clock_transition, clock_transitions, d, same);
        }

        Result<std::string> set_propagated_clock(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "objects", {K::clock, K::pin, K::port});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaPropagatedClockData d{};
            set_targets(d, targets(context, *refs));
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaPropagatedClockData &a, const le::StaPropagatedClockData &b) { return same_targets(a, b); };
            return STA_PUT(propagated_clock, propagated_clocks, d, same);
        }

        Result<std::string> set_clock_groups(const ParsedArgs &args, SdcContext &context)
        {
            le::StaClockGroupsData d{};
            if (args.has("-asynchronous"))
                d.kind = le::StaClockGroupsKind::ASYNCHRONOUS;
            else if (args.has("-logically_exclusive"))
                d.kind = le::StaClockGroupsKind::LOGICALLY_EXCLUSIVE;
            else if (args.has("-physically_exclusive"))
                d.kind = le::StaClockGroupsKind::PHYSICALLY_EXCLUSIVE;
            else
                return fail("STA-SDC-037", "set_clock_groups: give -asynchronous, -logically_exclusive or -physically_exclusive");
            if (args.has("-allow_paths") && d.kind != le::StaClockGroupsKind::ASYNCHRONOUS)
                return fail("STA-SDC-037", "set_clock_groups: -allow_paths needs -asynchronous");
            for (const ArgValue *group : args.all("-group"))
            {
                auto refs = objects(context, group->list, {K::clock});
                if (!refs)
                    return std::unexpected(refs.error());
                d.groups.push_back(util::join_tcl_list(targets(context, *refs).clocks));
            }
            d.allow_paths = args.has("-allow_paths");
            d.comment = args.text("-comment");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            d.name = args.has("-name") ? args.text("-name") : std::format("clock_groups_{}", d.sequence);
            auto same = [](const le::StaClockGroupsData &a, const le::StaClockGroupsData &b) { return a.name == b.name; };
            return STA_PUT(clock_groups, clock_groups, d, same);
        }

        Result<std::string> set_sense(const ParsedArgs &args, SdcContext &context)
        {
            le::StaClockSenseData d{};
            const std::string type = args.text("-type", "clock");
            if (type != "clock" && type != "data")
                return fail("STA-SDC-039", std::format("set_sense -type: '{}' isn't clock or data", type));
            d.data = type == "data";
            if (args.has("-positive"))
                d.sense = le::StaClockSenseKind::POSITIVE;
            else if (args.has("-negative"))
                d.sense = le::StaClockSenseKind::NEGATIVE;
            else if (args.has("-stop_propagation"))
                d.sense = le::StaClockSenseKind::STOP_PROPAGATION;
            else if (args.has("-pulse"))
            {
                const std::string pulse = args.text("-pulse");
                if (pulse == "rise_triggered_high_pulse")
                    d.sense = le::StaClockSenseKind::RISE_TRIGGERED_HIGH_PULSE;
                else if (pulse == "rise_triggered_low_pulse")
                    d.sense = le::StaClockSenseKind::RISE_TRIGGERED_LOW_PULSE;
                else if (pulse == "fall_triggered_high_pulse")
                    d.sense = le::StaClockSenseKind::FALL_TRIGGERED_HIGH_PULSE;
                else if (pulse == "fall_triggered_low_pulse")
                    d.sense = le::StaClockSenseKind::FALL_TRIGGERED_LOW_PULSE;
                else
                    return fail("STA-SDC-039", std::format("set_sense -pulse: '{}' isn't a pulse type", pulse));
            }
            else
                return fail("STA-SDC-039", "set_sense: give -positive, -negative, -stop_propagation or -pulse");
            if (auto wrong = model::check_clock_sense(d))
                return std::unexpected(*wrong);
            auto refs = take(context, args, "pins", {K::pin});
            if (!refs)
                return std::unexpected(refs.error());
            set_targets(d, targets(context, *refs));
            auto clocks = clock_names(context, args, "-clocks");
            if (!clocks)
                return std::unexpected(clocks.error());
            d.clocks = *clocks;
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaClockSenseData &a, const le::StaClockSenseData &b) { return same_targets(a, b) && a.data == b.data; };
            return STA_PUT(clock_sense, clock_senses, d, same);
        }

        Result<std::string> set_ideal_network(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "objects", {K::pin, K::port, K::net});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaIdealNetworkData d{};
            set_targets(d, targets(context, *refs));
            d.no_propagate = args.has("-no_propagate");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaIdealNetworkData &a, const le::StaIdealNetworkData &b) { return same_targets(a, b); };
            return STA_PUT(ideal_network, ideal_networks, d, same);
        }

        template <typename Data>
        Data ideal_value(SdcContext &context, const ParsedArgs &args, const std::vector<ObjectRef> &refs, std::string_view value)
        {
            Data d{};
            set_targets(d, targets(context, refs));
            d.value = args.number(value);
            d.rf = rise_fall(args);
            d.min_max = min_max(args);
            return d;
        }

        Result<std::string> set_ideal_latency(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "objects", {K::pin, K::port});
            if (!refs)
                return std::unexpected(refs.error());
            auto d = ideal_value<le::StaIdealLatencyData>(context, args, *refs, "delay");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaIdealLatencyData &a, const le::StaIdealLatencyData &b) {
                return same_targets(a, b) && a.rf == b.rf && a.min_max == b.min_max;
            };
            return STA_PUT(ideal_latency, ideal_latencies, d, same);
        }

        Result<std::string> set_ideal_transition(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "objects", {K::pin, K::port});
            if (!refs)
                return std::unexpected(refs.error());
            auto d = ideal_value<le::StaIdealTransitionData>(context, args, *refs, "transition");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaIdealTransitionData &a, const le::StaIdealTransitionData &b) {
                return same_targets(a, b) && a.rf == b.rf && a.min_max == b.min_max;
            };
            return STA_PUT(ideal_transition, ideal_transitions, d, same);
        }

        Result<std::string> set_clock_gating_check(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "objects", {K::clock, K::pin, K::cell});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaClockGatingCheckData d{};
            set_targets(d, targets(context, *refs));
            if (args.has("-setup"))
                d.setup = args.number("-setup");
            if (args.has("-hold"))
                d.hold = args.number("-hold");
            d.rf = rise_fall(args);
            d.active = args.has("-high") ? "high" : args.has("-low") ? "low" : "";
            auto same = [](const le::StaClockGatingCheckData &a, const le::StaClockGatingCheckData &b) {
                return same_targets(a, b) && a.rf == b.rf;
            };
            // A margin not given keeps the one set before (-setup, then -hold).
            for (le::StaClockGatingCheckId id : context.root().get_sta_mode_clock_gating_checks(context.mode()))
                if (const auto *old = context.root().get_sta_clock_gating_check(id); old && same(*old, d))
                {
                    if (!d.setup)
                        d.setup = old->setup;
                    if (!d.hold)
                        d.hold = old->hold;
                    if (d.active.empty())
                        d.active = old->active;
                }
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            return STA_PUT(clock_gating_check, clock_gating_checks, d, same);
        }

        Result<std::string> set_min_pulse_width(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "objects", {K::clock, K::pin, K::cell});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaMinPulseWidthData d{};
            set_targets(d, targets(context, *refs));
            d.value = args.number("value");
            d.level = args.has("-high") ? "high" : args.has("-low") ? "low" : "";
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaMinPulseWidthData &a, const le::StaMinPulseWidthData &b) { return same_targets(a, b) && a.level == b.level; };
            return STA_PUT(min_pulse_width, min_pulse_widths, d, same);
        }

        Result<std::string> set_max_time_borrow(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "objects", {K::clock, K::pin, K::cell});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaMaxTimeBorrowData d{};
            set_targets(d, targets(context, *refs));
            d.value = args.number("value");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaMaxTimeBorrowData &a, const le::StaMaxTimeBorrowData &b) { return same_targets(a, b); };
            return STA_PUT(max_time_borrow, max_time_borrows, d, same);
        }

        Result<std::string> set_clock_jitter(const ParsedArgs &args, SdcContext &context)
        {
            if (!args.has("-cycle") && !args.has("-duty_cycle"))
                return fail("STA-SDC-038", "set_clock_jitter needs -cycle or -duty_cycle");
            auto refs = take(context, args, "-clock", {K::clock});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaClockJitterData d{};
            set_targets(d, targets(context, *refs));
            if (args.has("-cycle"))
                d.cycle = args.number("-cycle");
            if (args.has("-duty_cycle"))
                d.duty_cycle = args.number("-duty_cycle");
            auto same = [](const le::StaClockJitterData &a, const le::StaClockJitterData &b) { return same_targets(a, b); };
            for (le::StaClockJitterId id : context.root().get_sta_mode_clock_jitters(context.mode()))
                if (const auto *old = context.root().get_sta_clock_jitter(id); old && same(*old, d))
                {
                    if (!d.cycle)
                        d.cycle = old->cycle;
                    if (!d.duty_cycle)
                        d.duty_cycle = old->duty_cycle;
                }
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            return STA_PUT(clock_jitter, clock_jitters, d, same);
        }

        FlagSpec time_flag(std::string name, std::string since = {})
        {
            return {.name = std::move(name), .type = ArgType::real, .unit = util::Quantity::time, .since = std::move(since)};
        }

        PositionalSpec time_arg(std::string name) { return {.name = std::move(name), .type = ArgType::real, .unit = util::Quantity::time, .required = true}; }

        PositionalSpec objects_arg(std::string name, bool required = true) { return {.name = std::move(name), .type = ArgType::objects, .required = required}; }

        std::vector<FlagSpec> rf_min_max() { return {{.name = "-rise"}, {.name = "-fall"}, {.name = "-min"}, {.name = "-max"}}; }
    }

    void register_clocks(CommandTable &table)
    {
        table.add({.name = "create_clock",
                   .spec = {.flags = {{.name = "-name", .type = ArgType::string},
                                      {.name = "-period", .type = ArgType::real, .unit = util::Quantity::time, .required = true},
                                      {.name = "-waveform", .type = ArgType::list},
                                      {.name = "-add"},
                                      {.name = "-comment", .type = ArgType::string}},
                            .positionals = {objects_arg("sources", false)}},
                   .handler = create_clock});
        table.add({.name = "create_generated_clock",
                   .spec = {.flags = {{.name = "-name", .type = ArgType::string},
                                      {.name = "-source", .type = ArgType::objects, .required = true},
                                      {.name = "-master_clock", .type = ArgType::objects},
                                      {.name = "-divide_by", .type = ArgType::integer},
                                      {.name = "-multiply_by", .type = ArgType::integer},
                                      {.name = "-duty_cycle", .type = ArgType::real},
                                      {.name = "-edges", .type = ArgType::list},
                                      {.name = "-edge_shift", .type = ArgType::list},
                                      {.name = "-invert"},
                                      {.name = "-preinvert", .since = "2.2"},
                                      {.name = "-combinational"},
                                      {.name = "-add"},
                                      {.name = "-comment", .type = ArgType::string}},
                            .positionals = {objects_arg("sources")},
                            .exclusive = {{"-divide_by", "-multiply_by", "-edges"}}},
                   .handler = create_generated_clock});
        {
            auto flags = rf_min_max();
            flags.push_back({.name = "-source"});
            flags.push_back({.name = "-early"});
            flags.push_back({.name = "-late"});
            flags.push_back({.name = "-clock", .type = ArgType::objects});
            flags.push_back(time_flag("-dynamic"));
            table.add({.name = "set_clock_latency",
                       .spec = {.flags = flags, .positionals = {time_arg("delay"), objects_arg("objects")}},
                       .handler = set_clock_latency});
        }
        table.add({.name = "set_clock_uncertainty",
                   .spec = {.flags = {{.name = "-from", .type = ArgType::objects},
                                      {.name = "-rise_from", .type = ArgType::objects},
                                      {.name = "-fall_from", .type = ArgType::objects},
                                      {.name = "-to", .type = ArgType::objects},
                                      {.name = "-rise_to", .type = ArgType::objects},
                                      {.name = "-fall_to", .type = ArgType::objects},
                                      {.name = "-setup"},
                                      {.name = "-hold"},
                                      {.name = "-rise"},
                                      {.name = "-fall"}},
                            .positionals = {time_arg("uncertainty"), objects_arg("objects", false)},
                            .exclusive = {{"-from", "-rise_from", "-fall_from"}, {"-to", "-rise_to", "-fall_to"}}},
                   .handler = set_clock_uncertainty});
        table.add({.name = "set_clock_transition",
                   .spec = {.flags = rf_min_max(), .positionals = {time_arg("transition"), objects_arg("clocks")}},
                   .handler = set_clock_transition});
        table.add({.name = "set_propagated_clock", .spec = {.positionals = {objects_arg("objects")}}, .handler = set_propagated_clock});
        table.add({.name = "set_clock_groups",
                   .spec = {.flags = {{.name = "-name", .type = ArgType::string},
                                      {.name = "-asynchronous"},
                                      {.name = "-logically_exclusive"},
                                      {.name = "-physically_exclusive"},
                                      {.name = "-allow_paths"},
                                      {.name = "-group", .type = ArgType::objects, .required = true, .repeatable = true},
                                      {.name = "-comment", .type = ArgType::string}},
                            .exclusive = {{"-asynchronous", "-logically_exclusive", "-physically_exclusive"}}},
                   .handler = set_clock_groups});
        const ArgSpec sense{.flags = {{.name = "-type", .type = ArgType::string},
                                      {.name = "-positive"},
                                      {.name = "-negative"},
                                      {.name = "-stop_propagation"},
                                      {.name = "-pulse", .type = ArgType::string},
                                      {.name = "-clocks", .type = ArgType::objects},
                                      {.name = "-clock", .type = ArgType::objects}},
                            .positionals = {objects_arg("pins")},
                            .exclusive = {{"-positive", "-negative", "-stop_propagation", "-pulse"}}};
        table.add({.name = "set_sense", .spec = sense, .handler = set_sense});
        // The older name; -clock for -clocks.
        table.add({.name = "set_clock_sense",
                   .spec = sense,
                   .handler = [](const ParsedArgs &args, SdcContext &context) -> Result<std::string> {
                       if (args.has("-clock") && !args.has("-clocks"))
                           return fail("STA-SDC-039", "set_clock_sense: use -clocks (set_sense)");
                       return set_sense(args, context);
                   }});
        table.add({.name = "set_ideal_network",
                   .spec = {.flags = {{.name = "-no_propagate"}}, .positionals = {objects_arg("objects")}},
                   .handler = set_ideal_network});
        table.add({.name = "set_ideal_latency",
                   .spec = {.flags = rf_min_max(), .positionals = {time_arg("delay"), objects_arg("objects")}},
                   .handler = set_ideal_latency});
        table.add({.name = "set_ideal_transition",
                   .spec = {.flags = rf_min_max(), .positionals = {time_arg("transition"), objects_arg("objects")}},
                   .handler = set_ideal_transition});
        table.add({.name = "set_clock_gating_check",
                   .spec = {.flags = {time_flag("-setup"), time_flag("-hold"), {.name = "-rise"}, {.name = "-fall"}, {.name = "-high"}, {.name = "-low"}},
                            .positionals = {objects_arg("objects", false)},
                            .exclusive = {{"-high", "-low"}}},
                   .handler = set_clock_gating_check});
        table.add({.name = "set_min_pulse_width",
                   .spec = {.flags = {{.name = "-high"}, {.name = "-low"}},
                            .positionals = {time_arg("value"), objects_arg("objects", false)},
                            .exclusive = {{"-high", "-low"}}},
                   .handler = set_min_pulse_width});
        table.add({.name = "set_max_time_borrow",
                   .spec = {.positionals = {time_arg("value"), objects_arg("objects")}},
                   .handler = set_max_time_borrow});
        table.add({.name = "set_clock_jitter",
                   .spec = {.flags = {{.name = "-clock", .type = ArgType::objects, .required = true, .since = "2.2"},
                                      time_flag("-cycle", "2.2"),
                                      time_flag("-duty_cycle", "2.2")}},
                   .handler = set_clock_jitter});
    }
}
