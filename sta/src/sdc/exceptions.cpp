// SDC's timing exceptions and path groups (plan §5.4.6, STA-034):
// set_false_path, set_multicycle_path, set_max_delay, set_min_delay,
// and group_path. Each exception is a StaException with one
// StaExceptionPoint per -from, -through (in order) and -to set. What they do
// to paths is search::Exceptions'; which wins is exception_priority below.

#include "sdc/command_table.hpp"
#include "sdc/constraint_util.hpp"
#include "sdc/exceptions.hpp"
#include "sdc/objects.hpp"

#include <algorithm>
#include <format>

namespace sta::sdc
{
    int kind_priority(le::StaExceptionKind kind)
    {
        switch (kind)
        {
        case le::StaExceptionKind::FALSE_PATH:
            return 3;
        case le::StaExceptionKind::MAX_DELAY:
        case le::StaExceptionKind::MIN_DELAY:
            return 2;
        case le::StaExceptionKind::MULTICYCLE:
            return 1;
        case le::StaExceptionKind::GROUP_PATH:
            return 0;
        }
        return 0;
    }

    int specificity(const ExceptionShape &s)
    {
        return (s.from_pins ? 16 : 0) + (s.to_pins ? 8 : 0) + (s.throughs ? 4 : 0) + (s.from_clocks ? 2 : 0) + (s.to_clocks ? 1 : 0);
    }

    bool overrides(const ExceptionShape &a, const ExceptionShape &b)
    {
        if (const int ka = kind_priority(a.kind), kb = kind_priority(b.kind); ka != kb)
            return ka > kb;
        if (const int sa = specificity(a), sb = specificity(b); sa != sb)
            return sa > sb;
        return a.sequence > b.sequence;
    }

    std::vector<const le::StaExceptionPointData *> exception_points(const le::Root &root, le::StaExceptionId id)
    {
        std::vector<const le::StaExceptionPointData *> out;
        for (const auto point_id : root.get_sta_exception_points(id))
            if (const auto *point = root.get_sta_exception_point(point_id))
                out.push_back(point);
        std::ranges::stable_sort(out, {}, [](const auto *p) {
            return std::pair{p->role == le::StaPointRole::FROM ? 0 : p->role == le::StaPointRole::THROUGH ? 1 : 2, p->through_index};
        });
        return out;
    }

    ExceptionShape shape(const le::Root &root, le::StaExceptionId id)
    {
        ExceptionShape out;
        const le::StaExceptionData *e = root.get_sta_exception(id);
        if (!e)
            return out;
        out.kind = e->kind;
        out.sequence = e->sequence;
        for (const auto point_id : root.get_sta_exception_points(id))
        {
            const le::StaExceptionPointData *p = root.get_sta_exception_point(point_id);
            if (!p)
                continue;
            const bool pins = !p->pins.empty() || !p->ports.empty() || !p->cells.empty() || !p->nets.empty();
            switch (p->role)
            {
            case le::StaPointRole::FROM:
                out.from_pins |= pins;
                out.from_clocks |= !p->clocks.empty();
                break;
            case le::StaPointRole::THROUGH:
                out.throughs = true;
                break;
            case le::StaPointRole::TO:
                out.to_pins |= pins;
                out.to_clocks |= !p->clocks.empty();
                break;
            }
        }
        return out;
    }

    namespace
    {
        using K = ObjectKind;
        using RF = le::StaRiseFall;
        using Kind = le::StaExceptionKind;

        // One point set before it is stored.
        struct PointSet
        {
            le::StaPointRole role{};
            int through_index = 0;
            RF rf = RF::BOTH;
            Targets targets;
        };

        // Whether a stored point set is `p`: its role, place and transition, and the
        // objects as named. The names come last, as most sets differ before them.
        bool same_point(const le::StaExceptionPointData &old, const PointSet &p)
        {
            return old.role == p.role && old.through_index == p.through_index && old.rf == p.rf &&
                   old.objects == p.targets.objects && old.clocks == p.targets.clocks;
        }

        // Whether a stored exception is on `points`, in whatever order it keeps them.
        bool same_points(const le::Root &root, le::StaExceptionId id, const std::vector<PointSet> &points)
        {
            const auto &ids = root.get_sta_exception_points(id);
            // A command's sets all differ in role or place, so as many stored
            // ones, with one for each, are the same sets.
            return std::ranges::all_of(points,
                                       [&](const PointSet &p)
                                       {
                                           return std::ranges::any_of(ids,
                                                                      [&](const auto point_id)
                                                                      {
                                                                          const auto *old = root.get_sta_exception_point(point_id);
                                                                          return old && same_point(*old, p);
                                                                      });
                                       }) &&
                   std::ranges::count_if(ids, [&](const auto point_id) { return root.get_sta_exception_point(point_id) != nullptr; }) ==
                       std::ssize(points);
        }

        // The -from/-through/-to options, in the order given.
        Result<std::vector<PointSet>> point_sets(SdcContext &context, const ParsedArgs &args)
        {
            std::vector<PointSet> out;
            auto add = [&](le::StaPointRole role, int index, RF rf, const ArgValue &value, KindSet kinds) -> Result<void> {
                auto refs = objects(context, value.list, kinds);
                if (!refs)
                    return std::unexpected(refs.error());
                out.push_back({role, index, rf, targets(context, *refs)});
                return {};
            };
            const KindSet ends{K::clock, K::port, K::pin, K::cell};
            for (const auto &[flag, value] : args.all_of({"-from", "-rise_from", "-fall_from"}))
                if (auto ok = add(le::StaPointRole::FROM, 0, flag == "-rise_from" ? RF::RISE : flag == "-fall_from" ? RF::FALL : RF::BOTH, *value, ends);
                    !ok)
                    return std::unexpected(ok.error());
            int index = 0;
            for (const auto &[flag, value] : args.all_of({"-through", "-rise_through", "-fall_through"}))
                if (auto ok = add(le::StaPointRole::THROUGH, index++,
                                  flag == "-rise_through" ? RF::RISE : flag == "-fall_through" ? RF::FALL : RF::BOTH, *value,
                                  {K::port, K::pin, K::cell, K::net});
                    !ok)
                    return std::unexpected(ok.error());
            for (const auto &[flag, value] : args.all_of({"-to", "-rise_to", "-fall_to"}))
                if (auto ok = add(le::StaPointRole::TO, 0, flag == "-rise_to" ? RF::RISE : flag == "-fall_to" ? RF::FALL : RF::BOTH, *value, ends);
                    !ok)
                    return std::unexpected(ok.error());
            return out;
        }

        // Stores an exception and its point sets, replacing an earlier one of
        // the same kind, checks, transition and points.
        Result<std::string> put(SdcContext &context, le::StaExceptionData data, const std::vector<PointSet> &points)
        {
            const auto listed = context.root().get_sta_mode_exceptions(context.mode());
            const std::vector ids(listed.begin(), listed.end());
            for (const auto id : ids)
            {
                const le::StaExceptionData *old = context.root().get_sta_exception(id);
                if (!old || old->kind != data.kind)
                    continue;
                // A path is in one group: a group_path on the same points replaces any other.
                const bool same = data.kind == Kind::GROUP_PATH || (old->setup_hold == data.setup_hold && old->rf == data.rf);
                if (same && same_points(context.root(), id, points))
                    if (auto deleted = context.view().delete_sta_exception(id); !deleted)
                        return refused(deleted.error());
            }
            auto made = context.view().create_sta_exception(data);
            if (!made)
                return refused(made.error());
            for (const PointSet &p : points)
            {
                le::StaExceptionPointData d{};
                d.exception = *made;
                d.role = p.role;
                d.through_index = p.through_index;
                d.rf = p.rf;
                set_targets(d, p.targets);
                if (auto point = context.view().create_sta_exception_point(d); !point)
                    return refused(point.error());
            }
            return std::string();
        }

        Result<std::string> exception(const ParsedArgs &args, SdcContext &context, Kind kind, const char *command)
        {
            auto points = point_sets(context, args);
            if (!points)
                return std::unexpected(points.error());
            if (points->empty())
                return fail("STA-SDC-050", std::format("{} needs -from, -through or -to", command));
            le::StaExceptionData d{};
            d.kind = kind;
            d.setup_hold = setup_hold(args);
            d.rf = rise_fall(args);
            d.start = args.has("-start");
            d.end = args.has("-end");
            d.multiplier = 0;
            d.value = 0;
            d.ignore_clock_latency = args.has("-ignore_clock_latency");
            d.probe = args.has("-probe");
            d.comment = args.text("-comment");
            d.default_group = false;
            if (kind == Kind::MULTICYCLE)
                d.multiplier = static_cast<int>(args.integer("path_multiplier"));
            if (kind == Kind::MAX_DELAY || kind == Kind::MIN_DELAY)
            {
                d.value = args.number("delay");
                // A max delay is a setup check, a min delay a hold check.
                d.setup_hold = kind == Kind::MAX_DELAY ? le::StaSetupHold::SETUP : le::StaSetupHold::HOLD;
            }
            if (d.probe)
                context.report("STA-SDC-045", util::Severity::warning, std::format("{} -probe is recorded but not applied", command));
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            return put(context, std::move(d), *points);
        }

        Handler exception_command(Kind kind, const char *command)
        {
            return [kind, command](const ParsedArgs &args, SdcContext &context) { return exception(args, context, kind, command); };
        }

        Result<std::string> group_path(const ParsedArgs &args, SdcContext &context)
        {
            if (args.has("-name") == args.has("-default"))
                return fail("STA-SDC-051", "group_path needs -name or -default (not both)");
            auto points = point_sets(context, args);
            if (!points)
                return std::unexpected(points.error());
            if (points->empty())
                return fail("STA-SDC-050", "group_path needs -from, -through or -to");
            const std::string name = args.text("-name");
            if (args.has("-default") && args.has("-weight"))
                return fail("STA-SDC-051", "group_path -default takes no -weight");
            if (!name.empty())
            {
                // The group: made on first use (weight 1); a later
                // -weight changes it.
                std::optional<le::StaPathGroupId> group;
                for (const auto id : context.root().get_sta_mode_path_groups(context.mode()))
                    if (const auto *g = context.root().get_sta_path_group(id); g && g->name == name)
                        group = id;
                if (!group)
                {
                    le::StaPathGroupData g{};
                    g.name = name;
                    g.weight = args.number("-weight", 1.0);
                    if (auto s = stamp(context, g); !s)
                        return std::unexpected(s.error());
                    if (auto made = context.view().create_sta_path_group(g); !made)
                        return refused(made.error());
                }
                else if (args.has("-weight"))
                {
                    le::StaPathGroupChanges changes;
                    changes.weight = args.number("-weight");
                    if (auto updated = context.view().update_sta_path_group(*group, changes); !updated)
                        return refused(updated.error());
                }
            }
            le::StaExceptionData d{};
            d.kind = Kind::GROUP_PATH;
            d.setup_hold = le::StaSetupHold::BOTH;
            d.rf = RF::BOTH;
            d.start = d.end = d.ignore_clock_latency = d.probe = false;
            d.multiplier = 0;
            d.value = 0;
            d.comment = args.text("-comment");
            d.group = name;
            d.default_group = args.has("-default");
            if (auto s = stamp(context, d); !s)
                return std::unexpected(s.error());
            return put(context, std::move(d), *points);
        }

        std::vector<FlagSpec> point_flags()
        {
            std::vector<FlagSpec> out;
            for (const char *name : {"-from", "-rise_from", "-fall_from", "-to", "-rise_to", "-fall_to"})
                out.push_back({.name = name, .type = ArgType::objects});
            for (const char *name : {"-through", "-rise_through", "-fall_through"})
                out.push_back({.name = name, .type = ArgType::objects, .repeatable = true});
            return out;
        }

        const std::vector<std::vector<std::string>> point_exclusive = {{"-from", "-rise_from", "-fall_from"}, {"-to", "-rise_to", "-fall_to"}};
    }

    void register_exceptions(CommandTable &table)
    {
        auto common = [](std::initializer_list<const char *> flags) {
            std::vector<FlagSpec> out = point_flags();
            for (const char *name : flags)
                out.push_back({.name = name});
            out.push_back({.name = "-comment", .type = ArgType::string});
            return out;
        };
        auto exclusive = [](std::vector<std::vector<std::string>> more) {
            std::vector<std::vector<std::string>> out = point_exclusive;
            out.insert(out.end(), more.begin(), more.end());
            return out;
        };

        table.add({.name = "set_false_path",
                   .spec = {.flags = common({"-setup", "-hold", "-rise", "-fall"}), .exclusive = exclusive({{"-setup", "-hold"}, {"-rise", "-fall"}})},
                   .handler = exception_command(Kind::FALSE_PATH, "set_false_path")});
        table.add({.name = "set_multicycle_path",
                   .spec = {.flags = common({"-setup", "-hold", "-rise", "-fall", "-start", "-end"}),
                            .positionals = {{.name = "path_multiplier", .type = ArgType::integer, .required = true}},
                            .exclusive = exclusive({{"-setup", "-hold"}, {"-rise", "-fall"}, {"-start", "-end"}})},
                   .handler = exception_command(Kind::MULTICYCLE, "set_multicycle_path")});
        for (const bool max : {true, false})
        {
            auto flags = common({"-rise", "-fall", "-ignore_clock_latency"});
            flags.push_back({.name = "-probe", .since = "2.2"});
            table.add({.name = max ? "set_max_delay" : "set_min_delay",
                       .spec = {.flags = flags,
                                .positionals = {{.name = "delay", .type = ArgType::real, .unit = util::Quantity::time, .required = true}},
                                .exclusive = exclusive({{"-rise", "-fall"}})},
                       .handler = max ? exception_command(Kind::MAX_DELAY, "set_max_delay") : exception_command(Kind::MIN_DELAY, "set_min_delay")});
        }
        {
            std::vector<FlagSpec> flags = point_flags();
            flags.push_back({.name = "-name", .type = ArgType::string});
            flags.push_back({.name = "-default"});
            flags.push_back({.name = "-weight", .type = ArgType::real});
            flags.push_back({.name = "-comment", .type = ArgType::string});
            table.add({.name = "group_path", .spec = {.flags = flags, .exclusive = point_exclusive}, .handler = group_path});
        }
    }
}
