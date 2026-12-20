// SDC's I/O delay and environment commands (plan §5.4.5, STA-033). Each makes
// or replaces constraint objects (schema_ext.py _io_classes). A setting on the
// same objects replaces only the rise/fall and min/max cases it covers
// (STA_PUT_SPLIT), so `-max` then `-min` keeps both, and a plain value
// replaces all four. What they mean for timing is §5.7's and STA-110's.

#include "liberty/compiled.hpp"
#include "sdc/command_table.hpp"
#include "sdc/constraint_util.hpp"
#include "sdc/objects.hpp"

#include <algorithm>
#include <format>

namespace sta::sdc
{
    namespace
    {
        using K = ObjectKind;

        // Words naming the current design (`[current_design]`, its name or
        // its token) apply design-wide: they are dropped, and `design` is set.
        std::vector<std::string> without_design(const SdcContext &context, const std::vector<std::string> &words, bool &design)
        {
            std::string name;
            if (const le::DesignData *d = context.root().get_design(context.mode_data().current_design))
                name = d->name;
            else if (context.netlist())
                name = context.netlist()->top_name();
            std::vector<std::string> out;
            design = false;
            for (const std::string &word : words)
            {
                if (!name.empty() && (word == name || word == "design:" + name || (word.starts_with("design:") && word.ends_with("/" + name))))
                    design = true;
                else
                    out.push_back(word);
            }
            return out;
        }

        Result<std::vector<ObjectRef>> objects_or_design(SdcContext &context, const ParsedArgs &args, std::string_view name, KindSet kinds,
                                                         bool &design)
        {
            if (!args.has(name))
            {
                design = true;
                return std::vector<ObjectRef>{};
            }
            const auto words = without_design(context, args.list(name), design);
            return objects(context, words, kinds);
        }

        Result<void> non_negative(double value, std::string_view command)
        {
            if (value < 0)
                return fail("STA-SDC-038", std::format("{}: the value can't be negative", command));
            return {};
        }

        // ------------------------------------------------------------------
        // set_input_delay, set_output_delay

        Result<std::string> io_delay(const ParsedArgs &args, SdcContext &context, bool output)
        {
            const char *command = output ? "set_output_delay" : "set_input_delay";
            if ((args.has("-clock_fall") || args.has("-level_sensitive")) && !args.has("-clock"))
                return fail("STA-SDC-041", std::format("{}: -clock_fall and -level_sensitive need -clock", command));
            auto refs = take(context, args, "objects", {K::port, K::pin});
            if (!refs)
                return std::unexpected(refs.error());
            auto clocks = clock_names(context, args, "-clock");
            if (!clocks)
                return std::unexpected(clocks.error());
            if (clocks->size() > 1)
                return fail("STA-SDC-041", std::format("{}: -clock takes one clock", command));
            auto reference = take(context, args, "-reference_pin", {K::pin, K::port});
            if (!reference)
                return std::unexpected(reference.error());
            le::StaIoDelayData d{};
            set_targets(d, targets(context, *refs));
            d.output = output;
            d.value = args.number("delay");
            d.clock = clocks->empty() ? std::string() : clocks->front();
            d.clock_fall = args.has("-clock_fall");
            d.level_sensitive = args.has("-level_sensitive");
            d.rf = rise_fall(args);
            d.min_max = min_max(args);
            d.add_delay = args.has("-add_delay");
            d.network_latency_included = args.has("-network_latency_included");
            d.source_latency_included = args.has("-source_latency_included");
            if (!reference->empty())
            {
                const Targets r = targets(context, *reference);
                if (r.pins.empty())
                    return fail("STA-SDC-041", std::format("{}: -reference_pin takes a pin", command));
                d.reference_pin = r.pins.front();
                d.reference_object = r.objects.front();
            }
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            // Without -add_delay, a delay replaces the objects' delays relative
            // to any clock; with it, only those relative to the same clock edge.
            auto same = [](const le::StaIoDelayData &old, const le::StaIoDelayData &now) {
                if (old.output != now.output || !same_targets(old, now))
                    return false;
                return !now.add_delay || (old.clock == now.clock && old.clock_fall == now.clock_fall && old.level_sensitive == now.level_sensitive);
            };
            return STA_PUT_SPLIT(io_delay, io_delays, d, same);
        }

        // ------------------------------------------------------------------
        // Port and net environment

        Result<std::string> set_load(const ParsedArgs &args, SdcContext &context)
        {
            const double value = args.number("value");
            if (auto ok = non_negative(value, "set_load"); !ok)
                return std::unexpected(ok.error());
            auto refs = take(context, args, "objects", {K::port, K::net});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaPortLoadData d{};
            set_targets(d, targets(context, *refs));
            d.value = value;
            d.pin_load = args.has("-pin_load");
            d.wire_load = args.has("-wire_load");
            d.subtract_pin_load = args.has("-subtract_pin_load");
            d.rf = rise_fall(args);
            d.min_max = min_max(args);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaPortLoadData &a, const le::StaPortLoadData &b) {
                return same_targets(a, b) && a.pin_load == b.pin_load && a.wire_load == b.wire_load && a.subtract_pin_load == b.subtract_pin_load;
            };
            return STA_PUT_SPLIT(port_load, port_loads, d, same);
        }

        Result<std::string> set_driving_cell(const ParsedArgs &args, SdcContext &context)
        {
            std::string cell_name = args.has("-lib_cell") ? args.text("-lib_cell") : args.text("-cell");
            if (cell_name.empty())
                return fail("STA-SDC-042", "set_driving_cell: -lib_cell is required");
            std::string library = args.text("-library");
            if (const std::size_t slash = cell_name.find('/'); slash != std::string::npos && library.empty())
            {
                library = cell_name.substr(0, slash);
                cell_name = cell_name.substr(slash + 1);
            }
            std::string pin = args.text("-pin");
            const std::string from_pin = args.text("-from_pin");
            // Check the cell and its pins when libraries are loaded.
            if (const liberty::CompiledLibraries *libs = context.libraries())
            {
                const liberty::CompiledCell *cell = nullptr;
                for (const auto &lib : libs->libraries())
                    if (library.empty() || lib->name() == library)
                        if ((cell = lib->cell(cell_name)))
                        {
                            library = lib->name();
                            break;
                        }
                if (!cell)
                    return fail("STA-SDC-042", std::format("set_driving_cell: no loaded library has a cell {}", cell_name));
                if (pin.empty())
                {
                    std::vector<std::string> outputs;
                    for (const auto &p : cell->pins)
                        if (p.direction == le::StaPinDirection::OUTPUT || p.direction == le::StaPinDirection::INOUT)
                            outputs.push_back(p.name);
                    if (outputs.size() != 1)
                        return fail("STA-SDC-042", std::format("set_driving_cell: {} has {} outputs; give -pin", cell_name, outputs.size()));
                    pin = outputs.front();
                }
                const int to = cell->pin(pin);
                if (to < 0 || cell->pins[static_cast<std::size_t>(to)].direction == le::StaPinDirection::INPUT)
                    return fail("STA-SDC-042", std::format("set_driving_cell: {} has no output {}", cell_name, pin));
                if (!from_pin.empty())
                {
                    const int from = cell->pin(from_pin);
                    const bool arc = from >= 0 && std::ranges::any_of(cell->arcs, [&](const liberty::CompiledArc &a) { return a.from_pin == from && a.to_pin == to; });
                    if (!arc)
                        return fail("STA-SDC-042", std::format("set_driving_cell: {} has no arc from {} to {}", cell_name, from_pin, pin));
                }
            }
            auto refs = take(context, args, "ports", {K::port});
            if (!refs)
                return std::unexpected(refs.error());
            auto clocks = clock_names(context, args, "-clock");
            if (!clocks)
                return std::unexpected(clocks.error());
            le::StaDrivingCellData d{};
            set_targets(d, targets(context, *refs));
            d.lib_cell = cell_name;
            d.library = library;
            d.pin = pin;
            d.from_pin = from_pin;
            d.input_transition_rise = args.number("-input_transition_rise");
            d.input_transition_fall = args.number("-input_transition_fall");
            d.dont_scale = args.has("-dont_scale");
            d.no_design_rule = args.has("-no_design_rule");
            d.clock = clocks->empty() ? std::string() : clocks->front();
            d.clock_fall = args.has("-clock_fall");
            d.rf = rise_fall(args);
            d.min_max = min_max(args);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaDrivingCellData &a, const le::StaDrivingCellData &b) {
                return same_targets(a, b) && a.clock == b.clock && a.clock_fall == b.clock_fall;
            };
            return STA_PUT_SPLIT(driving_cell, driving_cells, d, same);
        }

        Result<std::string> set_drive(const ParsedArgs &args, SdcContext &context)
        {
            const double value = args.number("resistance");
            if (auto ok = non_negative(value, "set_drive"); !ok)
                return std::unexpected(ok.error());
            auto refs = take(context, args, "ports", {K::port});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaDriveData d{};
            set_targets(d, targets(context, *refs));
            d.value = value;
            d.rf = rise_fall(args);
            d.min_max = min_max(args);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaDriveData &a, const le::StaDriveData &b) { return same_targets(a, b); };
            return STA_PUT_SPLIT(drive, drives, d, same);
        }

        Result<std::string> set_input_transition(const ParsedArgs &args, SdcContext &context)
        {
            const double value = args.number("transition");
            if (auto ok = non_negative(value, "set_input_transition"); !ok)
                return std::unexpected(ok.error());
            auto refs = take(context, args, "ports", {K::port});
            if (!refs)
                return std::unexpected(refs.error());
            auto clocks = clock_names(context, args, "-clock");
            if (!clocks)
                return std::unexpected(clocks.error());
            le::StaInputTransitionData d{};
            set_targets(d, targets(context, *refs));
            d.value = value;
            d.clock = clocks->empty() ? std::string() : clocks->front();
            d.clock_fall = args.has("-clock_fall");
            d.rf = rise_fall(args);
            d.min_max = min_max(args);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaInputTransitionData &a, const le::StaInputTransitionData &b) {
                return same_targets(a, b) && a.clock == b.clock && a.clock_fall == b.clock_fall;
            };
            return STA_PUT_SPLIT(input_transition, input_transitions, d, same);
        }

        Result<std::string> set_fanout_load(const ParsedArgs &args, SdcContext &context)
        {
            const double value = args.number("value");
            if (auto ok = non_negative(value, "set_fanout_load"); !ok)
                return std::unexpected(ok.error());
            auto refs = take(context, args, "ports", {K::port});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaFanoutLoadData d{};
            set_targets(d, targets(context, *refs));
            d.value = value;
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaFanoutLoadData &a, const le::StaFanoutLoadData &b) { return same_targets(a, b); };
            return STA_PUT(fanout_load, fanout_loads, d, same);
        }

        Result<std::string> set_port_fanout_number(const ParsedArgs &args, SdcContext &context)
        {
            const auto value = args.integer("value");
            if (auto ok = non_negative(static_cast<double>(value), "set_port_fanout_number"); !ok)
                return std::unexpected(ok.error());
            auto refs = take(context, args, "ports", {K::port});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaPortFanoutNumberData d{};
            set_targets(d, targets(context, *refs));
            d.value = static_cast<int>(value);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaPortFanoutNumberData &a, const le::StaPortFanoutNumberData &b) { return same_targets(a, b); };
            return STA_PUT(port_fanout_number, port_fanout_numbers, d, same);
        }

        Result<std::string> set_resistance(const ParsedArgs &args, SdcContext &context)
        {
            const double value = args.number("value");
            if (auto ok = non_negative(value, "set_resistance"); !ok)
                return std::unexpected(ok.error());
            auto refs = take(context, args, "nets", {K::net});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaResistanceData d{};
            set_targets(d, targets(context, *refs));
            d.value = value;
            d.min_max = min_max(args);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaResistanceData &a, const le::StaResistanceData &b) { return same_targets(a, b); };
            return STA_PUT_SPLIT(resistance, resistances, d, same);
        }

        // ------------------------------------------------------------------
        // Design rules

        Handler drv_limit(le::StaDrvKind kind, const char *command)
        {
            return [kind, command](const ParsedArgs &args, SdcContext &context) -> Result<std::string> {
                const double value = args.number("value");
                if (auto ok = non_negative(value, command); !ok)
                    return std::unexpected(ok.error());
                bool design = false;
                auto refs = objects_or_design(context, args, "objects", {K::clock, K::port, K::pin, K::cell}, design);
                if (!refs)
                    return std::unexpected(refs.error());
                le::StaDrvLimitData d{};
                set_targets(d, targets(context, *refs));
                if (design)
                    d.objects.insert(d.objects.begin(), "[current_design]");
                d.kind = kind;
                d.value = value;
                d.clock_path = args.has("-clock_path");
                d.data_path = args.has("-data_path");
                d.rf = rise_fall(args);
                if (auto s = stamp(context, d); !s)
                    return std::unexpected(s.error());
                auto same = [](const le::StaDrvLimitData &a, const le::StaDrvLimitData &b) {
                    return a.kind == b.kind && same_targets(a, b) && a.clock_path == b.clock_path && a.data_path == b.data_path && a.rf == b.rf;
                };
                return STA_PUT(drv_limit, drv_limits, d, same);
            };
        }

        // ------------------------------------------------------------------
        // Case analysis

        Result<std::string> put_case(SdcContext &context, const std::vector<std::string> &words, le::StaCaseValue value, bool logic)
        {
            auto refs = objects(context, words, {K::port, K::pin});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaCaseAnalysisData d{};
            set_targets(d, targets(context, *refs));
            d.value = value;
            d.logic = logic;
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaCaseAnalysisData &a, const le::StaCaseAnalysisData &b) { return same_targets(a, b); };
            return STA_PUT(case_analysis, case_analyses, d, same);
        }

        Result<std::string> set_case_analysis(const ParsedArgs &args, SdcContext &context)
        {
            const std::string text = args.text("value");
            le::StaCaseValue value{};
            if (text == "0" || text == "zero")
                value = le::StaCaseValue::ZERO;
            else if (text == "1" || text == "one")
                value = le::StaCaseValue::ONE;
            else if (text == "rising" || text == "rise")
                value = le::StaCaseValue::RISING;
            else if (text == "falling" || text == "fall")
                value = le::StaCaseValue::FALLING;
            else
                return fail("STA-SDC-046", std::format("set_case_analysis: '{}' isn't 0, 1, zero, one, rising or falling", text));
            return put_case(context, args.list("objects"), value, false);
        }

        Handler set_logic(le::StaCaseValue value)
        {
            return [value](const ParsedArgs &args, SdcContext &context) { return put_case(context, args.list("objects"), value, true); };
        }

        // ------------------------------------------------------------------
        // set_disable_timing, set_data_check

        Result<std::string> set_disable_timing(const ParsedArgs &args, SdcContext &context)
        {
            auto refs = take(context, args, "objects", {K::cell, K::pin, K::port, K::lib_cell, K::lib_pin});
            if (!refs)
                return std::unexpected(refs.error());
            const std::string from = args.text("-from"), to = args.text("-to");
            if (!from.empty() || !to.empty())
                for (const ObjectRef &ref : *refs)
                {
                    // -from/-to name pins of each cell's library cell.
                    const liberty::CompiledCell *cell = nullptr;
                    if (ref.kind == K::cell)
                        cell = context.netlist()->instances()[ref.a].cell;
                    else if (ref.kind == K::lib_cell)
                        cell = &context.libraries()->libraries()[ref.a]->cells()[ref.b];
                    else
                        return fail("STA-SDC-043", std::format("set_disable_timing: -from and -to apply to cells, not the {} {}", class_name(ref.kind),
                                                               full_name(context, ref)));
                    if (!cell)
                        return fail("STA-SDC-043", std::format("set_disable_timing: {} has no library cell", full_name(context, ref)));
                    for (const std::string &name : {from, to})
                        if (!name.empty() && cell->pin(name) < 0)
                            return fail("STA-SDC-043", std::format("set_disable_timing: {} has no pin {}", cell->name, name));
                }
            le::StaDisableTimingData d{};
            set_targets(d, targets(context, *refs));
            d.from_pin = from;
            d.to_pin = to;
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaDisableTimingData &a, const le::StaDisableTimingData &b) {
                return same_targets(a, b) && a.from_pin == b.from_pin && a.to_pin == b.to_pin;
            };
            return STA_PUT(disable_timing, disabled_timings, d, same);
        }

        Result<std::string> set_data_check(const ParsedArgs &args, SdcContext &context)
        {
            auto side = [&](std::string_view all, std::string_view rise, std::string_view fall, le::StaRiseFall &rf) -> Result<Targets> {
                std::string_view flag = args.has(all) ? all : args.has(rise) ? rise : args.has(fall) ? fall : std::string_view();
                rf = flag == rise ? le::StaRiseFall::RISE : flag == fall ? le::StaRiseFall::FALL : le::StaRiseFall::BOTH;
                if (flag.empty())
                    return fail("STA-SDC-044", "set_data_check needs a -from and a -to pin");
                auto refs = take(context, args, flag, {K::pin, K::port});
                if (!refs)
                    return std::unexpected(refs.error());
                return targets(context, *refs);
            };
            le::StaDataCheckData d{};
            auto from = side("-from", "-rise_from", "-fall_from", d.from_rf);
            if (!from)
                return std::unexpected(from.error());
            auto to = side("-to", "-rise_to", "-fall_to", d.to_rf);
            if (!to)
                return std::unexpected(to.error());
            auto clocks = clock_names(context, args, "-clock");
            if (!clocks)
                return std::unexpected(clocks.error());
            d.from_pins = from->pins;
            d.from_ports = from->ports;
            d.from_objects = from->objects;
            d.to_pins = to->pins;
            d.to_ports = to->ports;
            d.to_objects = to->objects;
            d.setup_hold = setup_hold(args);
            d.clock = clocks->empty() ? std::string() : clocks->front();
            d.value = args.number("value");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaDataCheckData &a, const le::StaDataCheckData &b) {
                return a.from_objects == b.from_objects && a.to_objects == b.to_objects && a.from_rf == b.from_rf && a.to_rf == b.to_rf &&
                       a.setup_hold == b.setup_hold && a.clock == b.clock;
            };
            return STA_PUT(data_check, data_checks, d, same);
        }

        // ------------------------------------------------------------------
        // set_timing_derate

        Result<std::string> set_timing_derate(const ParsedArgs &args, SdcContext &context)
        {
            const double value = args.number("derate");
            if (!(value > 0))
                return fail("STA-SDC-038", "set_timing_derate: the derate must be positive");
            bool design = false;
            auto refs = objects_or_design(context, args, "objects", {K::cell, K::net, K::pin, K::lib_cell}, design);
            if (!refs)
                return std::unexpected(refs.error());
            le::StaDerateData d{};
            set_targets(d, targets(context, *refs));
            d.value = value;
            d.early_late = args.has("-early") == args.has("-late") ? le::StaEarlyLate::BOTH
                           : args.has("-early")                    ? le::StaEarlyLate::EARLY
                                                                   : le::StaEarlyLate::LATE;
            d.rf = rise_fall(args);
            d.cell_delay = args.has("-cell_delay");
            d.net_delay = args.has("-net_delay");
            d.cell_check = args.has("-cell_check");
            d.clock = args.has("-clock");
            d.data = args.has("-data");
            d.static_delay = args.has("-static");
            d.dynamic_delay = args.has("-dynamic");
            d.increment = args.has("-increment");
            d.min_period = args.has("-min_period");
            d.min_pulse_width = args.has("-min_pulse_width");
            d.aocvm_guardband = args.has("-aocvm_guardband");
            d.pocvm_guardband = args.has("-pocvm_guardband");
            d.pocvm_coefficient_scale_factor = args.has("-pocvm_coefficient_scale_factor");
            d.pocvm_subtract_sigma_factor_from_nominal = args.has("-pocvm_subtract_sigma_factor_from_nominal");
            if (d.pocvm_subtract_sigma_factor_from_nominal)
                context.report("STA-SDC-045", util::Severity::warning,
                               "set_timing_derate -pocvm_subtract_sigma_factor_from_nominal is recorded but not applied");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaDerateData &a, const le::StaDerateData &b) {
                return same_targets(a, b) && a.early_late == b.early_late && a.rf == b.rf && a.cell_delay == b.cell_delay && a.net_delay == b.net_delay &&
                       a.cell_check == b.cell_check && a.clock == b.clock && a.data == b.data && a.static_delay == b.static_delay &&
                       a.dynamic_delay == b.dynamic_delay && a.increment == b.increment && a.min_period == b.min_period &&
                       a.min_pulse_width == b.min_pulse_width && a.aocvm_guardband == b.aocvm_guardband && a.pocvm_guardband == b.pocvm_guardband &&
                       a.pocvm_coefficient_scale_factor == b.pocvm_coefficient_scale_factor &&
                       a.pocvm_subtract_sigma_factor_from_nominal == b.pocvm_subtract_sigma_factor_from_nominal;
            };
            return STA_PUT(derate, derates, d, same);
        }

        std::vector<FlagSpec> flags(std::initializer_list<std::string_view> names)
        {
            std::vector<FlagSpec> out;
            for (std::string_view name : names)
                out.push_back({.name = std::string(name)});
            return out;
        }

        PositionalSpec value_arg(std::string name, std::optional<util::Quantity> unit, ArgType type = ArgType::real)
        {
            return {.name = std::move(name), .type = type, .unit = unit, .required = true};
        }

        PositionalSpec objects_arg(std::string name, bool required = true) { return {.name = std::move(name), .type = ArgType::objects, .required = required}; }
    }

    void register_io(CommandTable &table)
    {
        for (const bool output : {false, true})
        {
            auto f = flags({"-clock_fall", "-level_sensitive", "-rise", "-fall", "-max", "-min", "-add_delay", "-network_latency_included",
                            "-source_latency_included"});
            f.push_back({.name = "-clock", .type = ArgType::objects});
            f.push_back({.name = "-reference_pin", .type = ArgType::objects});
            table.add({.name = output ? "set_output_delay" : "set_input_delay",
                       .spec = {.flags = f, .positionals = {value_arg("delay", util::Quantity::time), objects_arg("objects")}},
                       .handler = [output](const ParsedArgs &args, SdcContext &context) { return io_delay(args, context, output); }});
        }
        {
            auto f = flags({"-min", "-max", "-pin_load", "-wire_load", "-subtract_pin_load"});
            f.push_back({.name = "-rise", .since = "2.2"});
            f.push_back({.name = "-fall", .since = "2.2"});
            table.add({.name = "set_load",
                       .spec = {.flags = f, .positionals = {value_arg("value", util::Quantity::capacitance), objects_arg("objects")}},
                       .handler = set_load});
        }
        {
            auto f = flags({"-rise", "-fall", "-min", "-max", "-dont_scale", "-no_design_rule", "-clock_fall"});
            for (const char *name : {"-lib_cell", "-cell", "-library", "-pin", "-from_pin"})
                f.push_back({.name = name, .type = ArgType::string});
            f.push_back({.name = "-input_transition_rise", .type = ArgType::real, .unit = util::Quantity::time});
            f.push_back({.name = "-input_transition_fall", .type = ArgType::real, .unit = util::Quantity::time});
            f.push_back({.name = "-clock", .type = ArgType::objects});
            table.add({.name = "set_driving_cell", .spec = {.flags = f, .positionals = {objects_arg("ports")}, .exclusive = {{"-lib_cell", "-cell"}}},
                       .handler = set_driving_cell});
        }
        table.add({.name = "set_drive",
                   .spec = {.flags = flags({"-rise", "-fall", "-min", "-max"}),
                            .positionals = {value_arg("resistance", util::Quantity::resistance), objects_arg("ports")}},
                   .handler = set_drive});
        {
            auto f = flags({"-rise", "-fall", "-min", "-max", "-clock_fall"});
            f.push_back({.name = "-clock", .type = ArgType::objects});
            table.add({.name = "set_input_transition",
                       .spec = {.flags = f, .positionals = {value_arg("transition", util::Quantity::time), objects_arg("ports")}},
                       .handler = set_input_transition});
        }
        table.add({.name = "set_fanout_load", .spec = {.positionals = {value_arg("value", std::nullopt), objects_arg("ports")}}, .handler = set_fanout_load});
        table.add({.name = "set_port_fanout_number",
                   .spec = {.positionals = {value_arg("value", std::nullopt, ArgType::integer), objects_arg("ports")}},
                   .handler = set_port_fanout_number});
        table.add({.name = "set_resistance",
                   .spec = {.flags = flags({"-min", "-max"}), .positionals = {value_arg("value", util::Quantity::resistance), objects_arg("nets")}},
                   .handler = set_resistance});

        table.add({.name = "set_max_transition",
                   .spec = {.flags = flags({"-clock_path", "-data_path", "-rise", "-fall"}),
                            .positionals = {value_arg("value", util::Quantity::time), objects_arg("objects")}},
                   .handler = drv_limit(le::StaDrvKind::MAX_TRANSITION, "set_max_transition")});
        table.add({.name = "set_max_capacitance",
                   .spec = {.flags = {{.name = "-clock_path", .since = "2.2"}, {.name = "-data_path", .since = "2.2"}},
                            .positionals = {value_arg("value", util::Quantity::capacitance), objects_arg("objects")}},
                   .handler = drv_limit(le::StaDrvKind::MAX_CAPACITANCE, "set_max_capacitance")});
        table.add({.name = "set_min_capacitance",
                   .spec = {.positionals = {value_arg("value", util::Quantity::capacitance), objects_arg("objects")}},
                   .handler = drv_limit(le::StaDrvKind::MIN_CAPACITANCE, "set_min_capacitance")});
        table.add({.name = "set_max_fanout",
                   .spec = {.positionals = {value_arg("value", std::nullopt), objects_arg("objects")}},
                   .handler = drv_limit(le::StaDrvKind::MAX_FANOUT, "set_max_fanout")});

        table.add({.name = "set_case_analysis",
                   .spec = {.positionals = {{.name = "value", .required = true}, objects_arg("objects")}},
                   .handler = set_case_analysis});
        table.add({.name = "set_logic_zero", .spec = {.positionals = {objects_arg("objects")}}, .handler = set_logic(le::StaCaseValue::ZERO)});
        table.add({.name = "set_logic_one", .spec = {.positionals = {objects_arg("objects")}}, .handler = set_logic(le::StaCaseValue::ONE)});
        table.add({.name = "set_logic_dc", .spec = {.positionals = {objects_arg("objects")}}, .handler = set_logic(le::StaCaseValue::DONT_CARE)});

        table.add({.name = "set_disable_timing",
                   .spec = {.flags = {{.name = "-from", .type = ArgType::string}, {.name = "-to", .type = ArgType::string}},
                            .positionals = {objects_arg("objects")}},
                   .handler = set_disable_timing});
        {
            std::vector<FlagSpec> f = flags({"-setup", "-hold"});
            for (const char *name : {"-from", "-rise_from", "-fall_from", "-to", "-rise_to", "-fall_to", "-clock"})
                f.push_back({.name = name, .type = ArgType::objects});
            table.add({.name = "set_data_check",
                       .spec = {.flags = f,
                                .positionals = {value_arg("value", util::Quantity::time)},
                                .exclusive = {{"-from", "-rise_from", "-fall_from"}, {"-to", "-rise_to", "-fall_to"}, {"-setup", "-hold"}}},
                       .handler = set_data_check});
        }
        {
            auto f = flags({"-early", "-late", "-rise", "-fall", "-cell_delay", "-net_delay", "-cell_check", "-clock", "-data", "-static", "-dynamic",
                            "-increment"});
            for (const char *name : {"-min_period", "-min_pulse_width", "-aocvm_guardband", "-pocvm_guardband", "-pocvm_coefficient_scale_factor",
                                     "-pocvm_subtract_sigma_factor_from_nominal"})
                f.push_back({.name = name, .since = "2.2"});
            table.add({.name = "set_timing_derate",
                       .spec = {.flags = f, .positionals = {value_arg("derate", std::nullopt), objects_arg("objects", false)}},
                       .handler = set_timing_derate});
        }
    }
}
