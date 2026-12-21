// SDC's operating-condition, wire-load, multi-voltage, power and area
// commands (plan §5.4.5, STA-035). Each makes or replaces constraint objects
// (schema_ext.py _condition_classes). Names of library objects are checked
// against the loaded libraries when there are any; what the settings mean
// for delay calculation is §5.7's and §5.11's.

#include "liberty/compiled.hpp"
#include "sdc/command_table.hpp"
#include "sdc/constraint_util.hpp"
#include "sdc/objects.hpp"

#include <format>

namespace sta::sdc
{
    namespace
    {
        using K = ObjectKind;

        // Libraries to look in: the named one, else every loaded library;
        // none loaded means nothing can be checked yet.
        Result<std::vector<le::LibertyLibraryId>> libraries_to_search(const SdcContext &context, const std::string &library, std::string_view command)
        {
            std::vector<le::LibertyLibraryId> out;
            const liberty::CompiledLibraries *libs = context.libraries();
            if (!libs || libs->libraries().empty())
                return out;
            for (const auto &lib : libs->libraries())
                if (library.empty() || lib->name() == library)
                    if (const le::LibertyLibraryId id = context.root().get_liberty_library_by_name(lib->name()); id.valid())
                        out.push_back(id);
            if (out.empty())
                return fail("STA-SDC-052", std::format("{}: no library {} is loaded", command, library));
            return out;
        }

        template <typename ListFn, typename GetFn>
        Result<void> check_name(const SdcContext &context, const std::string &library, const std::string &name, std::string_view what,
                                std::string_view command, ListFn list, GetFn get)
        {
            if (name.empty())
                return {};
            auto libs = libraries_to_search(context, library, command);
            if (!libs)
                return std::unexpected(libs.error());
            if (libs->empty())
                return {};
            for (const le::LibertyLibraryId lib : *libs)
                for (const auto id : list(context.root(), lib))
                    if (const auto *d = get(context.root(), id); d && d->name == name)
                        return {};
            return fail("STA-SDC-052", std::format("{}: no loaded library has {} {}", command, what, name));
        }

        Result<void> check_condition(const SdcContext &context, const std::string &library, const std::string &name)
        {
            return check_name(
                context, library, name, "operating conditions", "set_operating_conditions",
                [](const le::Root &r, le::LibertyLibraryId l) -> const auto & { return r.get_liberty_library_operating_conditions(l); },
                [](const le::Root &r, auto id) { return r.get_liberty_operating_conditions(id); });
        }

        Result<std::string> set_operating_conditions(const ParsedArgs &args, SdcContext &context)
        {
            const std::string condition = args.text("condition"), max = args.text("-max"), min = args.text("-min");
            if (condition.empty() && max.empty() && min.empty())
                return fail("STA-SDC-053", "set_operating_conditions needs a condition, -max or -min");
            if (!condition.empty() && (!max.empty() || !min.empty()))
                return fail("STA-SDC-053", "set_operating_conditions takes a condition or -max/-min, not both");
            const std::string library = args.text("-library");
            const std::string max_library = args.text("-max_library", library), min_library = args.text("-min_library", library);
            for (const auto &[name, lib] : {std::pair{condition, library}, std::pair{max, max_library}, std::pair{min, min_library}})
                if (auto ok = check_condition(context, lib, name); !ok)
                    return std::unexpected(ok.error());
            le::StaAnalysisType type = le::StaAnalysisType::NONE;
            if (args.has("-analysis_type"))
            {
                const std::string t = args.text("-analysis_type");
                if (t == "single")
                    type = le::StaAnalysisType::SINGLE;
                else if (t == "bc_wc")
                    type = le::StaAnalysisType::BC_WC;
                else if (t == "on_chip_variation")
                    type = le::StaAnalysisType::ON_CHIP_VARIATION;
                else
                    return fail("STA-SDC-053", std::format("set_operating_conditions -analysis_type: '{}' isn't single, bc_wc or on_chip_variation", t));
            }
            auto refs = take(context, args, "-object_list", {K::cell});
            if (!refs)
                return std::unexpected(refs.error());
            le::StaOperatingConditionsData d{};
            set_targets(d, targets(context, *refs));
            d.condition = condition;
            d.max_condition = max;
            d.min_condition = min;
            d.library = library;
            d.max_library = args.text("-max_library");
            d.min_library = args.text("-min_library");
            d.analysis_type = type;
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaOperatingConditionsData &a, const le::StaOperatingConditionsData &b) { return same_targets(a, b); };
            return STA_PUT(operating_conditions, operating_conditions, d, same);
        }

        // ------------------------------------------------------------------
        // Wire load

        Result<std::string> put_wire_load(SdcContext &context, le::StaWireLoadSettingData d, const ParsedArgs *args)
        {
            bool design = true;
            std::vector<ObjectRef> refs;
            if (args)
            {
                auto found = objects_or_design(context, *args, "objects", {K::cell, K::port}, design);
                if (!found)
                    return std::unexpected(found.error());
                refs = std::move(*found);
            }
            set_targets(d, targets(context, refs));
            if (design && d.objects.empty())
                d.objects.push_back("[current_design]");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaWireLoadSettingData &a, const le::StaWireLoadSettingData &b) { return a.kind == b.kind && same_targets(a, b); };
            return STA_PUT_SPLIT(wire_load_setting, wire_load_settings, d, same);
        }

        le::StaWireLoadSettingData wire_load(le::StaWireLoadKind kind)
        {
            le::StaWireLoadSettingData d{};
            d.kind = kind;
            d.min_max = le::StaMinMax::BOTH;
            d.wire_load_mode = le::StaWireLoadMode::TOP;
            d.block_size = 0;
            return d;
        }

        Result<std::string> set_wire_load_model(const ParsedArgs &args, SdcContext &context)
        {
            le::StaWireLoadSettingData d = wire_load(le::StaWireLoadKind::MODEL);
            d.name = args.text("-name");
            d.library = args.text("-library");
            d.min_max = min_max(args);
            if (auto ok = check_name(
                    context, d.library, d.name, "wire load", "set_wire_load_model",
                    [](const le::Root &r, le::LibertyLibraryId l) -> const auto & { return r.get_liberty_library_wire_loads(l); },
                    [](const le::Root &r, auto id) { return r.get_liberty_wire_load(id); });
                !ok)
                return std::unexpected(ok.error());
            return put_wire_load(context, std::move(d), &args);
        }

        Result<std::string> set_wire_load_selection_group(const ParsedArgs &args, SdcContext &context)
        {
            le::StaWireLoadSettingData d = wire_load(le::StaWireLoadKind::SELECTION_GROUP);
            d.name = args.text("group_name");
            d.library = args.text("-library");
            d.min_max = min_max(args);
            if (auto ok = check_name(
                    context, d.library, d.name, "wire load selection", "set_wire_load_selection_group",
                    [](const le::Root &r, le::LibertyLibraryId l) -> const auto & { return r.get_liberty_library_wire_load_selections(l); },
                    [](const le::Root &r, auto id) { return r.get_liberty_wire_load_selection(id); });
                !ok)
                return std::unexpected(ok.error());
            return put_wire_load(context, std::move(d), &args);
        }

        Result<std::string> set_wire_load_mode(const ParsedArgs &args, SdcContext &context)
        {
            le::StaWireLoadSettingData d = wire_load(le::StaWireLoadKind::MODE);
            const std::string mode = args.text("mode");
            if (mode == "top")
                d.wire_load_mode = le::StaWireLoadMode::TOP;
            else if (mode == "enclosed")
                d.wire_load_mode = le::StaWireLoadMode::ENCLOSED;
            else if (mode == "segmented")
                d.wire_load_mode = le::StaWireLoadMode::SEGMENTED;
            else
                return fail("STA-SDC-053", std::format("set_wire_load_mode: '{}' isn't top, enclosed or segmented", mode));
            return put_wire_load(context, std::move(d), nullptr);
        }

        Result<std::string> set_wire_load_min_block_size(const ParsedArgs &args, SdcContext &context)
        {
            le::StaWireLoadSettingData d = wire_load(le::StaWireLoadKind::MIN_BLOCK_SIZE);
            d.block_size = args.number("size");
            if (d.block_size < 0)
                return fail("STA-SDC-038", "set_wire_load_min_block_size: the size can't be negative");
            return put_wire_load(context, std::move(d), nullptr);
        }

        // ------------------------------------------------------------------
        // Multi-voltage

        Result<std::string> set_voltage(const ParsedArgs &args, SdcContext &context)
        {
            le::StaVoltageData d{};
            d.supplies = args.list("-object_list");
            d.value = args.number("max_case_voltage");
            if (args.has("-min"))
                d.min_value = args.number("-min");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaVoltageData &a, const le::StaVoltageData &b) { return a.supplies == b.supplies; };
            return STA_PUT(voltage, voltages, d, same);
        }

        Result<std::string> create_voltage_area(const ParsedArgs &args, SdcContext &context)
        {
            le::StaVoltageAreaData d{};
            d.name = args.text("-name");
            for (const std::string &word : args.list("-coordinate"))
            {
                double value = 0;
                auto [end, ec] = std::from_chars(word.data(), word.data() + word.size(), value);
                if (ec != std::errc() || end != word.data() + word.size())
                    return fail("STA-SDC-005", std::format("create_voltage_area -coordinate: '{}' isn't a number", word));
                d.coordinates.push_back(value);
            }
            if (!d.coordinates.empty() && (d.coordinates.size() < 4 || d.coordinates.size() % 2))
                return fail("STA-SDC-053", "create_voltage_area -coordinate takes x y pairs: two corners of a rectangle, or a polygon");
            d.guard_band_x = args.number("-guard_band_x");
            d.guard_band_y = args.number("-guard_band_y");
            if (d.guard_band_x < 0 || d.guard_band_y < 0)
                return fail("STA-SDC-038", "create_voltage_area: guard bands can't be negative");
            auto refs = take(context, args, "cells", {K::cell});
            if (!refs)
                return std::unexpected(refs.error());
            set_targets(d, targets(context, *refs));
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaVoltageAreaData &a, const le::StaVoltageAreaData &b) { return a.name == b.name; };
            return STA_PUT(voltage_area, voltage_areas, d, same);
        }

        // One StaLevelShifterRule per mode: each command sets its own fields.
        Result<std::string> level_shifter(SdcContext &context, const le::StaLevelShifterRuleChanges &changes)
        {
            const auto listed = context.root().get_sta_mode_level_shifter_rules(context.mode());
            if (!listed.empty())
            {
                if (auto updated = context.view().update_sta_level_shifter_rule(listed.front(), changes); !updated)
                    return refused(updated.error());
                return std::string();
            }
            le::StaLevelShifterRuleData d{};
            d.rule = changes.rule.value_or(le::StaLevelShifterRuleKind::ALL);
            d.threshold_voltage = changes.threshold_voltage.value_or(0.0);
            d.threshold_percent = changes.threshold_percent.value_or(0.0);
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            if (auto made = context.view().create_sta_level_shifter_rule(d); !made)
                return refused(made.error());
            return std::string();
        }

        Result<std::string> set_level_shifter_strategy(const ParsedArgs &args, SdcContext &context)
        {
            le::StaLevelShifterRuleChanges changes;
            const std::string rule = args.text("-rule", "all");
            if (rule == "all")
                changes.rule = le::StaLevelShifterRuleKind::ALL;
            else if (rule == "low_to_high")
                changes.rule = le::StaLevelShifterRuleKind::LOW_TO_HIGH;
            else if (rule == "high_to_low")
                changes.rule = le::StaLevelShifterRuleKind::HIGH_TO_LOW;
            else
                return fail("STA-SDC-053", std::format("set_level_shifter_strategy -rule: '{}' isn't all, low_to_high or high_to_low", rule));
            return level_shifter(context, changes);
        }

        Result<std::string> set_level_shifter_threshold(const ParsedArgs &args, SdcContext &context)
        {
            le::StaLevelShifterRuleChanges changes;
            changes.threshold_voltage = args.number("-voltage");
            changes.threshold_percent = args.number("-percent");
            if (*changes.threshold_voltage < 0 || *changes.threshold_percent < 0)
                return fail("STA-SDC-038", "set_level_shifter_threshold: thresholds can't be negative");
            return level_shifter(context, changes);
        }

        // ------------------------------------------------------------------
        // Power and area

        Result<double> power_value(const ParsedArgs &args, const SdcContext &context)
        {
            const double value = args.number("power");
            if (!args.has("unit"))
                return value * context.units().scale(util::Quantity::power);
            static constexpr std::pair<std::string_view, double> units[] = {{"GW", 1e9}, {"MW", 1e6}, {"KW", 1e3}, {"kW", 1e3}, {"W", 1.0},
                                                                            {"mW", 1e-3}, {"uW", 1e-6}, {"nW", 1e-9}, {"pW", 1e-12},
                                                                            {"fW", 1e-15}, {"aW", 1e-18}};
            const std::string unit = args.text("unit");
            for (const auto &[name, scale] : units)
                if (unit == name)
                    return value * scale;
            return fail("STA-SDC-053", std::format("'{}' isn't a power unit (GW, MW, KW, W, mW, uW, nW, pW, fW, aW)", unit));
        }

        Result<std::string> put_limit(SdcContext &context, le::StaDesignLimitKind kind, double value, std::string_view command)
        {
            if (value < 0)
                return fail("STA-SDC-038", std::format("{}: the limit can't be negative", command));
            le::StaDesignLimitData d{};
            d.kind = kind;
            d.value = value;
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            auto same = [](const le::StaDesignLimitData &a, const le::StaDesignLimitData &b) { return a.kind == b.kind; };
            return STA_PUT(design_limit, design_limits, d, same);
        }

        Handler power_limit(le::StaDesignLimitKind kind, const char *command)
        {
            return [kind, command](const ParsedArgs &args, SdcContext &context) -> Result<std::string> {
                auto value = power_value(args, context);
                if (!value)
                    return std::unexpected(value.error());
                return put_limit(context, kind, *value, command);
            };
        }

        Result<std::string> set_min_porosity(const ParsedArgs &, SdcContext &context)
        {
            context.report("STA-SDC-054", util::Severity::info, "set_min_porosity was dropped from SDC 2.2; ignored");
            return std::string();
        }
    }

    void register_conditions(CommandTable &table)
    {
        {
            std::vector<FlagSpec> flags;
            for (const char *name : {"-library", "-analysis_type", "-max", "-min", "-max_library", "-min_library"})
                flags.push_back({.name = name, .type = ArgType::string});
            flags.push_back({.name = "-object_list", .type = ArgType::objects});
            table.add({.name = "set_operating_conditions",
                       .spec = {.flags = flags, .positionals = {{.name = "condition"}}},
                       .handler = set_operating_conditions});
        }
        table.add({.name = "set_wire_load_model",
                   .spec = {.flags = {{.name = "-name", .type = ArgType::string, .required = true},
                                      {.name = "-library", .type = ArgType::string},
                                      {.name = "-min"},
                                      {.name = "-max"}},
                            .positionals = {{.name = "objects", .type = ArgType::objects}}},
                   .handler = set_wire_load_model});
        table.add({.name = "set_wire_load_selection_group",
                   .spec = {.flags = {{.name = "-library", .type = ArgType::string}, {.name = "-min"}, {.name = "-max"}},
                            .positionals = {{.name = "group_name", .required = true}, {.name = "objects", .type = ArgType::objects}}},
                   .handler = set_wire_load_selection_group});
        table.add({.name = "set_wire_load_mode", .spec = {.positionals = {{.name = "mode", .required = true}}}, .handler = set_wire_load_mode});
        table.add({.name = "set_wire_load_min_block_size",
                   .spec = {.positionals = {{.name = "size", .type = ArgType::real, .required = true}}},
                   .handler = set_wire_load_min_block_size});
        table.add({.name = "set_voltage",
                   .spec = {.flags = {{.name = "-min", .type = ArgType::real, .unit = util::Quantity::voltage},
                                      {.name = "-object_list", .type = ArgType::list}},
                            .positionals = {{.name = "max_case_voltage", .type = ArgType::real, .unit = util::Quantity::voltage, .required = true}}},
                   .handler = set_voltage});
        table.add({.name = "create_voltage_area",
                   .spec = {.flags = {{.name = "-name", .type = ArgType::string, .required = true},
                                      {.name = "-coordinate", .type = ArgType::list},
                                      {.name = "-guard_band_x", .type = ArgType::real},
                                      {.name = "-guard_band_y", .type = ArgType::real}},
                            .positionals = {{.name = "cells", .type = ArgType::objects, .required = true}}},
                   .handler = create_voltage_area});
        table.add({.name = "set_level_shifter_strategy",
                   .spec = {.flags = {{.name = "-rule", .type = ArgType::string}}},
                   .handler = set_level_shifter_strategy});
        table.add({.name = "set_level_shifter_threshold",
                   .spec = {.flags = {{.name = "-voltage", .type = ArgType::real, .unit = util::Quantity::voltage}, {.name = "-percent", .type = ArgType::real}}},
                   .handler = set_level_shifter_threshold});
        for (const bool dynamic : {true, false})
            table.add({.name = dynamic ? "set_max_dynamic_power" : "set_max_leakage_power",
                       .spec = {.positionals = {{.name = "power", .type = ArgType::real, .required = true}, {.name = "unit"}}},
                       .handler = dynamic ? power_limit(le::StaDesignLimitKind::MAX_DYNAMIC_POWER, "set_max_dynamic_power")
                                          : power_limit(le::StaDesignLimitKind::MAX_LEAKAGE_POWER, "set_max_leakage_power")});
        table.add({.name = "set_max_area",
                   .spec = {.positionals = {{.name = "area", .type = ArgType::real, .required = true}}},
                   .handler = [](const ParsedArgs &args, SdcContext &context) {
                       return put_limit(context, le::StaDesignLimitKind::MAX_AREA, args.number("area"), "set_max_area");
                   }});
        table.add({.name = "set_min_porosity",
                   .spec = {.positionals = {{.name = "args", .type = ArgType::list, .rest = true}}},
                   .handler = set_min_porosity});
    }
}
