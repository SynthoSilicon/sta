// SDC's remove_* and reset_* commands (plan §5.4.5 "Editing", STA-036). Each
// takes the named objects (or every object, when none are named) out of the
// mode's matching constraints: a constraint on other objects too keeps them;
// one left with no objects is deleted. -rise/-fall/-min/-max remove only those
// cases from the named objects. The generated delete_sta_* do the same to
// whole objects.

#include "sdc/command_table.hpp"
#include "sdc/constraint_util.hpp"
#include "sdc/objects.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <format>

namespace sta::sdc
{
    namespace
    {
        using K = ObjectKind;

        template <typename T>
        void split(const std::vector<T> &have, const std::vector<T> &given, bool all, std::vector<T> &rest, std::vector<T> &removed, bool &any)
        {
            rest.clear();
            removed.clear();
            for (const T &item : have)
                if (all || std::ranges::find(given, item) != given.end())
                {
                    removed.push_back(item);
                    any = true;
                }
                else
                    rest.push_back(item);
        }

        // The part of `d` on the given objects (`removed`) and the rest.
        template <typename Data>
        bool split_targets(const Data &d, const Targets &given, bool all, Data &rest, Data &removed)
        {
            bool any = false;
            rest = d;
            removed = d;
            if constexpr (requires { d.clocks; })
                split(d.clocks, given.clocks, all, rest.clocks, removed.clocks, any);
            if constexpr (requires { d.pins; })
                split(d.pins, given.pins, all, rest.pins, removed.pins, any);
            if constexpr (requires { d.ports; })
                split(d.ports, given.ports, all, rest.ports, removed.ports, any);
            if constexpr (requires { d.cells; })
                split(d.cells, given.cells, all, rest.cells, removed.cells, any);
            if constexpr (requires { d.nets; })
                split(d.nets, given.nets, all, rest.nets, removed.nets, any);
            if constexpr (requires { d.lib_cells; })
                split(d.lib_cells, given.lib_cells, all, rest.lib_cells, removed.lib_cells, any);
            if constexpr (requires { d.lib_pins; })
                split(d.lib_pins, given.lib_pins, all, rest.lib_pins, removed.lib_pins, any);
            if constexpr (requires { d.objects; })
            {
                bool named = false;
                split(d.objects, given.objects, all, rest.objects, removed.objects, named);
            }
            return any || all;
        }

        template <typename Data>
        bool has_targets(const Data &d)
        {
            bool any = false;
            if constexpr (requires { d.objects; })
                any |= !d.objects.empty();
            if constexpr (requires { d.clocks; })
                any |= !d.clocks.empty();
            if constexpr (requires { d.pins; })
                any |= !d.pins.empty();
            if constexpr (requires { d.ports; })
                any |= !d.ports.empty();
            if constexpr (requires { d.cells; })
                any |= !d.cells.empty();
            if constexpr (requires { d.nets; })
                any |= !d.nets.empty();
            return any;
        }

// Removes `given` (all objects when `all`) from the mode's objects of a class
// that `filter` accepts, and from them only the (rise|fall) × (min|max) cases
// in `cases` (cover bits). Returns how many objects it changed.
#define STA_REMOVE(snake, list, given, all, filter, cases)                                                                       \
    [&]() -> Result<std::string> {                                                                                               \
        const auto listed = context.root().get_sta_mode_##list(context.mode());                                                  \
        const std::vector ids(listed.begin(), listed.end());                                                                     \
        int changed = 0;                                                                                                         \
        for (auto id : ids)                                                                                                      \
        {                                                                                                                        \
            const auto *found = context.root().get_sta_##snake(id);                                                              \
            if (!found || !filter(*found))                                                                                       \
                continue;                                                                                                        \
            const auto old = *found;                                                                                             \
            auto rest = old, removed = old;                                                                                      \
            if (!split_targets(old, given, all, rest, removed))                                                                  \
                continue;                                                                                                        \
            if (auto deleted = context.view().delete_sta_##snake(id); !deleted)                                                 \
                return refused(deleted.error());                                                                                 \
            ++changed;                                                                                                           \
            if (has_targets(rest))                                                                                               \
                if (auto made = context.view().create_sta_##snake(rest); !made)                                                  \
                    return refused(made.error());                                                                                \
            for (const auto &[rf_, mm_] : decompose(cover_of(old) & ~(cases)))                                                   \
            {                                                                                                                    \
                auto left = removed;                                                                                             \
                set_cover(left, rf_, mm_);                                                                                       \
                if (auto made = context.view().create_sta_##snake(left); !made)                                                  \
                    return refused(made.error());                                                                                \
            }                                                                                                                    \
        }                                                                                                                        \
        return std::to_string(changed);                                                                                          \
    }()

        constexpr unsigned all_cases = 0b1111;

        auto any = [](const auto &) { return true; };

        // The named objects, and whether none were named (meaning all).
        Result<Targets> given(SdcContext &context, const ParsedArgs &args, std::string_view name, KindSet kinds, bool &all)
        {
            all = !args.has(name);
            auto refs = take(context, args, name, kinds);
            if (!refs)
                return std::unexpected(refs.error());
            return targets(context, *refs);
        }

        Handler remove_clocks(bool generated_only)
        {
            return [generated_only](const ParsedArgs &args, SdcContext &context) -> Result<std::string> {
                std::vector<std::string> names;
                const bool all = args.has("-all");
                if (!all)
                {
                    if (!args.has("clocks"))
                        return fail("STA-SDC-006", "give the clocks to remove, or -all");
                    auto refs = take(context, args, "clocks", {K::clock});
                    if (!refs)
                        return std::unexpected(refs.error());
                    names = targets(context, *refs).clocks;
                }
                const auto listed = context.root().get_sta_mode_clocks(context.mode());
                const std::vector ids(listed.begin(), listed.end());
                int removed = 0;
                for (const auto id : ids)
                {
                    const auto *clock = context.root().get_sta_clock(id);
                    if (!clock || (generated_only && !clock->generated) || (!all && std::ranges::find(names, clock->name) == names.end()))
                        continue;
                    if (auto deleted = context.view().delete_sta_clock(id); !deleted)
                        return refused(deleted.error());
                    ++removed;
                }
                return std::to_string(removed);
            };
        }

        Result<std::string> remove_clock_latency(const ParsedArgs &args, SdcContext &context)
        {
            bool all = false;
            auto g = given(context, args, "objects", {K::clock, K::pin, K::port}, all);
            if (!g)
                return std::unexpected(g.error());
            auto for_clocks = clock_names(context, args, "-clock");
            if (!for_clocks)
                return std::unexpected(for_clocks.error());
            const bool source = args.has("-source");
            const bool by_clock = args.has("-clock");
            auto filter = [&](const le::StaClockLatencyData &d) { return d.source_latency == source && (!by_clock || d.for_clocks == *for_clocks); };
            return STA_REMOVE(clock_latency, clock_latencies, *g, all, filter, all_cases);
        }

        Result<std::string> remove_clock_uncertainty(const ParsedArgs &args, SdcContext &context)
        {
            const le::StaSetupHold sh = setup_hold(args);
            auto clocks_of = [&](std::initializer_list<std::string_view> flags) -> Result<std::vector<std::string>> {
                for (std::string_view flag : flags)
                    if (args.has(flag))
                        return clock_names(context, args, flag);
                return std::vector<std::string>{};
            };
            auto from = clocks_of({"-from", "-rise_from", "-fall_from"});
            if (!from)
                return std::unexpected(from.error());
            auto to = clocks_of({"-to", "-rise_to", "-fall_to"});
            if (!to)
                return std::unexpected(to.error());
            const bool inter = !from->empty() || !to->empty();
            bool all = false;
            auto g = given(context, args, "objects", {K::clock, K::pin, K::port}, all);
            if (!g)
                return std::unexpected(g.error());
            if (inter)
                all = true;
            auto filter = [&](const le::StaClockUncertaintyData &d) {
                if (sh != le::StaSetupHold::BOTH && d.setup_hold != sh)
                    return false;
                if (inter)
                    return d.from_clocks == *from && d.to_clocks == *to;
                return d.from_clocks.empty();
            };
            return STA_REMOVE(clock_uncertainty, clock_uncertainties, *g, all, filter, all_cases);
        }

        Result<std::string> remove_clock_groups(const ParsedArgs &args, SdcContext &context)
        {
            std::optional<le::StaClockGroupsKind> kind;
            if (args.has("-asynchronous"))
                kind = le::StaClockGroupsKind::ASYNCHRONOUS;
            else if (args.has("-logically_exclusive"))
                kind = le::StaClockGroupsKind::LOGICALLY_EXCLUSIVE;
            else if (args.has("-physically_exclusive"))
                kind = le::StaClockGroupsKind::PHYSICALLY_EXCLUSIVE;
            if (!args.has("-all") && !args.has("-name"))
                return fail("STA-SDC-006", "remove_clock_groups: give -name or -all");
            const std::vector<std::string> names = args.list("-name");
            auto filter = [&](const le::StaClockGroupsData &d) {
                return (!kind || d.kind == *kind) && (args.has("-all") || std::ranges::find(names, d.name) != names.end());
            };
            const Targets none;
            return STA_REMOVE(clock_groups, clock_groups, none, true, filter, all_cases);
        }

        Handler remove_io_delay(bool output)
        {
            return [output](const ParsedArgs &args, SdcContext &context) -> Result<std::string> {
                bool all = false;
                auto g = given(context, args, "objects", {K::port, K::pin}, all);
                if (!g)
                    return std::unexpected(g.error());
                auto clocks = clock_names(context, args, "-clock");
                if (!clocks)
                    return std::unexpected(clocks.error());
                const bool by_clock = args.has("-clock");
                const std::string clock = clocks->empty() ? std::string() : clocks->front();
                auto filter = [&](const le::StaIoDelayData &d) {
                    return d.output == output && (!by_clock || d.clock == clock) && (!args.has("-clock_fall") || d.clock_fall) &&
                           (!args.has("-level_sensitive") || d.level_sensitive);
                };
                return STA_REMOVE(io_delay, io_delays, *g, all, filter, cover(rise_fall(args), min_max(args)));
            };
        }

        Result<std::string> remove_disable_timing(const ParsedArgs &args, SdcContext &context)
        {
            bool all = false;
            auto g = given(context, args, "objects", {K::cell, K::pin, K::port, K::lib_cell, K::lib_pin}, all);
            if (!g)
                return std::unexpected(g.error());
            const std::string from = args.text("-from"), to = args.text("-to");
            auto filter = [&](const le::StaDisableTimingData &d) { return d.from_pin == from && d.to_pin == to; };
            return STA_REMOVE(disable_timing, disabled_timings, *g, all, filter, all_cases);
        }

        Result<std::string> remove_data_check(const ParsedArgs &args, SdcContext &context)
        {
            auto names = [&](std::initializer_list<std::string_view> flags) -> Result<std::optional<std::vector<std::string>>> {
                for (std::string_view flag : flags)
                    if (args.has(flag))
                    {
                        auto refs = take(context, args, flag, {K::pin, K::port});
                        if (!refs)
                            return std::unexpected(refs.error());
                        return targets(context, *refs).objects;
                    }
                return std::nullopt;
            };
            auto from = names({"-from", "-rise_from", "-fall_from"});
            if (!from)
                return std::unexpected(from.error());
            auto to = names({"-to", "-rise_to", "-fall_to"});
            if (!to)
                return std::unexpected(to.error());
            auto clocks = clock_names(context, args, "-clock");
            if (!clocks)
                return std::unexpected(clocks.error());
            const le::StaSetupHold sh = setup_hold(args);
            const std::string clock = clocks->empty() ? std::string() : clocks->front();
            int removed = 0;
            const auto listed = context.root().get_sta_mode_data_checks(context.mode());
            const std::vector ids(listed.begin(), listed.end());
            for (const auto id : ids)
            {
                const auto *d = context.root().get_sta_data_check(id);
                if (!d || (*from && d->from_objects != **from) || (*to && d->to_objects != **to) || (sh != le::StaSetupHold::BOTH && d->setup_hold != sh) ||
                    (args.has("-clock") && d->clock != clock))
                    continue;
                if (auto deleted = context.view().delete_sta_data_check(id); !deleted)
                    return refused(deleted.error());
                ++removed;
            }
            return std::to_string(removed);
        }

        Result<std::string> reset_timing_derate(const ParsedArgs &, SdcContext &context)
        {
            const Targets none;
            return STA_REMOVE(derate, derates, none, true, any, all_cases);
        }

        // A plain remove: the named objects out of every constraint of the class.
#define STA_PLAIN_REMOVE(snake, list, kinds)                                                                                     \
    [](const ParsedArgs &args, SdcContext &context) -> Result<std::string> {                                                     \
        bool all = false;                                                                                                        \
        auto g = given(context, args, "objects", kinds, all);                                                                    \
        if (!g)                                                                                                                  \
            return std::unexpected(g.error());                                                                                   \
        return STA_REMOVE(snake, list, *g, all, any, all_cases);                                                                 \
    }

        PositionalSpec objects_arg(bool required = true) { return {.name = "objects", .type = ArgType::objects, .required = required}; }
    }

    void register_removes(CommandTable &table)
    {
        const ArgSpec clocks{.flags = {{.name = "-all"}}, .positionals = {{.name = "clocks", .type = ArgType::objects}}};
        table.add({.name = "remove_clock", .spec = clocks, .handler = remove_clocks(false)});
        table.add({.name = "remove_generated_clock", .spec = clocks, .handler = remove_clocks(true)});
        table.add({.name = "remove_clock_latency",
                   .spec = {.flags = {{.name = "-source"}, {.name = "-clock", .type = ArgType::objects}}, .positionals = {objects_arg()}},
                   .handler = remove_clock_latency});
        {
            std::vector<FlagSpec> flags = {{.name = "-setup"}, {.name = "-hold"}, {.name = "-rise"}, {.name = "-fall"}};
            for (const char *name : {"-from", "-rise_from", "-fall_from", "-to", "-rise_to", "-fall_to"})
                flags.push_back({.name = name, .type = ArgType::objects});
            table.add({.name = "remove_clock_uncertainty",
                       .spec = {.flags = flags, .positionals = {objects_arg(false)}, .exclusive = {{"-from", "-rise_from", "-fall_from"}, {"-to", "-rise_to", "-fall_to"}}},
                       .handler = remove_clock_uncertainty});
        }
        table.add({.name = "remove_clock_transition",
                   .spec = {.positionals = {objects_arg()}},
                   .handler = STA_PLAIN_REMOVE(clock_transition, clock_transitions, (KindSet{K::clock}))});
        table.add({.name = "remove_propagated_clock",
                   .spec = {.positionals = {objects_arg()}},
                   .handler = STA_PLAIN_REMOVE(propagated_clock, propagated_clocks, (KindSet{K::clock, K::pin, K::port}))});
        table.add({.name = "remove_clock_groups",
                   .spec = {.flags = {{.name = "-asynchronous"},
                                      {.name = "-logically_exclusive"},
                                      {.name = "-physically_exclusive"},
                                      {.name = "-name", .type = ArgType::list},
                                      {.name = "-all"}},
                            .exclusive = {{"-asynchronous", "-logically_exclusive", "-physically_exclusive"}, {"-name", "-all"}}},
                   .handler = remove_clock_groups});
        for (const bool output : {false, true})
            table.add({.name = output ? "remove_output_delay" : "remove_input_delay",
                       .spec = {.flags = {{.name = "-clock", .type = ArgType::objects},
                                          {.name = "-clock_fall"},
                                          {.name = "-level_sensitive"},
                                          {.name = "-rise"},
                                          {.name = "-fall"},
                                          {.name = "-max"},
                                          {.name = "-min"}},
                                .positionals = {objects_arg()}},
                       .handler = remove_io_delay(output)});
        table.add({.name = "remove_case_analysis",
                   .spec = {.positionals = {objects_arg()}},
                   .handler = STA_PLAIN_REMOVE(case_analysis, case_analyses, (KindSet{K::port, K::pin}))});
        table.add({.name = "remove_disable_timing",
                   .spec = {.flags = {{.name = "-from", .type = ArgType::string}, {.name = "-to", .type = ArgType::string}}, .positionals = {objects_arg()}},
                   .handler = remove_disable_timing});
        table.add({.name = "remove_ideal_network",
                   .spec = {.positionals = {objects_arg()}},
                   .handler = STA_PLAIN_REMOVE(ideal_network, ideal_networks, (KindSet{K::port, K::pin, K::net}))});
        {
            std::vector<FlagSpec> flags = {{.name = "-setup"}, {.name = "-hold"}, {.name = "-clock", .type = ArgType::objects}};
            for (const char *name : {"-from", "-rise_from", "-fall_from", "-to", "-rise_to", "-fall_to"})
                flags.push_back({.name = name, .type = ArgType::objects});
            table.add({.name = "remove_data_check",
                       .spec = {.flags = flags, .exclusive = {{"-from", "-rise_from", "-fall_from"}, {"-to", "-rise_to", "-fall_to"}, {"-setup", "-hold"}}},
                       .handler = remove_data_check});
        }
        table.add({.name = "reset_timing_derate", .handler = reset_timing_derate});
        table.add({.name = "remove_driving_cell",
                   .spec = {.positionals = {objects_arg()}},
                   .handler = STA_PLAIN_REMOVE(driving_cell, driving_cells, (KindSet{K::port}))});
        table.add({.name = "remove_clock_gating_check",
                   .spec = {.positionals = {objects_arg(false)}},
                   .handler = STA_PLAIN_REMOVE(clock_gating_check, clock_gating_checks, (KindSet{K::clock, K::pin, K::port, K::cell}))});
    }
}
