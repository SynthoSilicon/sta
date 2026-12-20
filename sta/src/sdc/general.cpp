// SDC's general commands (plan §5.4.5, STA-030): set_units,
// set_hierarchy_separator, current_design, current_instance, and the
// synthesis-only commands accepted and ignored.

#include "model/mode.hpp"
#include "sdc/command_table.hpp"

#include <algorithm>
#include <format>

namespace sta::sdc
{
    namespace
    {
        Result<std::string> update_mode(SdcContext &context, const le::StaModeChanges &changes)
        {
            if (auto updated = context.view().update_sta_mode(context.mode(), changes); !updated)
                return fail("STA-SDC-012", updated.error());
            return std::string();
        }

        Result<std::string> set_units(const ParsedArgs &args, SdcContext &context)
        {
            le::StaModeChanges changes;
            struct Unit
            {
                const char *flag;
                util::Quantity quantity;
                std::optional<double> le::StaModeChanges::*field;
            };
            static constexpr Unit units[] = {
                {"-time", util::Quantity::time, &le::StaModeChanges::time_unit},
                {"-capacitance", util::Quantity::capacitance, &le::StaModeChanges::capacitance_unit},
                {"-resistance", util::Quantity::resistance, &le::StaModeChanges::resistance_unit},
                {"-voltage", util::Quantity::voltage, &le::StaModeChanges::voltage_unit},
                {"-current", util::Quantity::current, &le::StaModeChanges::current_unit},
                {"-power", util::Quantity::power, &le::StaModeChanges::power_unit},
            };
            for (const Unit &unit : units)
                if (args.has(unit.flag))
                {
                    auto scale = util::parse_unit(args.text(unit.flag), unit.quantity);
                    if (!scale)
                        return fail("STA-SDC-012", std::format("set_units {}: {}", unit.flag, scale.error().text));
                    changes.*unit.field = *scale;
                }
            return update_mode(context, changes);
        }

        Result<std::string> set_hierarchy_separator(const ParsedArgs &args, SdcContext &context)
        {
            const std::string separator = args.text("separator");
            if (separator.size() != 1 || model::hierarchy_separators.find(separator[0]) == std::string_view::npos)
                return fail("STA-SDC-013", std::format("set_hierarchy_separator: '{}' isn't one of {}", separator, model::hierarchy_separators));
            le::StaModeChanges changes;
            changes.hierarchy_separator = separator;
            return update_mode(context, changes);
        }

        // The design called `name`, preferring the linked one.
        le::DesignId find_design(const SdcContext &context, std::string_view name)
        {
            if (const netlist::FlatNetlist *n = context.netlist(); n && n->top_name() == name)
                return n->top();
            for (le::DesignId id : context.root().get_design_ids())
                if (const le::DesignData *design = context.root().get_design(id); design && design->name == name)
                    return id;
            return {};
        }

        Result<std::string> current_design(const ParsedArgs &args, SdcContext &context)
        {
            if (!args.has("design"))
            {
                if (const le::DesignData *design = context.root().get_design(context.mode_data().current_design))
                    return design->name;
                return context.netlist() ? context.netlist()->top_name() : std::string();
            }
            const std::string name = args.text("design");
            const le::DesignId id = find_design(context, name);
            if (!id.valid())
                return fail("STA-SDC-014", std::format("current_design: there is no design {}", name));
            if (const netlist::FlatNetlist *n = context.netlist(); n && n->top() != id)
                return fail("STA-SDC-014",
                            std::format("current_design {}: the linked design is {} (sta_link -top selects another)", name, n->top_name()));
            le::StaModeChanges changes;
            changes.current_design = id;
            if (auto updated = update_mode(context, changes); !updated)
                return updated;
            return name;
        }

        Result<std::string> current_instance(const ParsedArgs &args, SdcContext &context)
        {
            le::StaModeChanges changes;
            std::string path = context.mode_data().current_instance;
            if (!args.has("instance"))
                path.clear();
            else
            {
                const netlist::FlatNetlist *n = context.netlist();
                if (!n)
                    return fail("STA-SDC-015", "current_instance: no design is linked (sta_link)");
                // SDC names use the mode's separator; the netlist uses '/'.
                std::string name = args.text("instance");
                const char separator = context.mode_data().hierarchy_separator.empty() ? '/' : context.mode_data().hierarchy_separator[0];
                std::ranges::replace(name, separator, '/');
                std::string_view rest = name;
                if (rest.starts_with('/'))
                {
                    path.clear();
                    rest.remove_prefix(1);
                }
                while (!rest.empty())
                {
                    const std::size_t slash = rest.find('/');
                    const std::string_view part = rest.substr(0, slash);
                    rest = slash == std::string_view::npos ? std::string_view() : rest.substr(slash + 1);
                    if (part.empty() || part == ".")
                        continue;
                    if (part == "..")
                    {
                        if (path.empty())
                            return fail("STA-SDC-015", "current_instance: .. goes above the top");
                        const std::size_t up = path.rfind('/');
                        path = up == std::string::npos ? std::string() : path.substr(0, up);
                        continue;
                    }
                    path = path.empty() ? std::string(part) : path + "/" + std::string(part);
                }
                if (!path.empty() && n->find_hier_instance(path) == netlist::none)
                    return fail("STA-SDC-015", std::format("current_instance: {} isn't a hierarchical instance of {}", path, n->top_name()));
            }
            changes.current_instance = path;
            if (auto updated = update_mode(context, changes); !updated)
                return updated;
            return path;
        }

        // Synthesis and implementation commands real SDC files carry: they
        // don't affect timing, so they're accepted and ignored.
        constexpr const char *synthesis_only[] = {
            "old_set_dont_touch",       "old_set_dont_touch_network", "old_set_dont_use",        "old_set_ideal_net",       "old_set_fix_hold",
            "old_set_fix_multiple_port_nets", "old_set_critical_range", "old_set_cost_priority",  "old_set_flatten",         "old_set_ungroup",
            "old_set_structure",        "old_set_boundary_optimization", "old_set_auto_disable_drc_nets", "old_set_size_only", "old_set_prefer",
            "old_set_dont_retime",      "old_set_compile_directives", "old_set_max_net_length",  "old_set_local_link_library",
        };
    }

    void register_general(CommandTable &table)
    {
        table.add({.name = "set_units",
                   .spec = {.flags = {{.name = "-time", .type = ArgType::string},
                                      {.name = "-capacitance", .type = ArgType::string},
                                      {.name = "-resistance", .type = ArgType::string},
                                      {.name = "-voltage", .type = ArgType::string},
                                      {.name = "-current", .type = ArgType::string},
                                      {.name = "-power", .type = ArgType::string}}},
                   .handler = set_units});
        table.add({.name = "set_hierarchy_separator",
                   .spec = {.positionals = {{.name = "separator", .required = true}}},
                   .handler = set_hierarchy_separator});
        table.add({.name = "current_design", .spec = {.positionals = {{.name = "design"}}}, .handler = current_design});
        table.add({.name = "current_instance", .spec = {.positionals = {{.name = "instance"}}}, .handler = current_instance});
        for (const char *name : synthesis_only)
            table.add({.name = name, .ignored = true});
    }
}
