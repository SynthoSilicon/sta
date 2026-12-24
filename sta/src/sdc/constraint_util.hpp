#pragma once
// Helpers SDC constraint commands share (STA-032…035): taking object
// arguments, stamping and filling constraint objects, and putting them in
// the mode so it holds the effective constraints (plan §5.4.4).

#include "sdc/command_table.hpp"
#include "netlist/flat_netlist.hpp"
#include "sdc/objects.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <format>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace sta::sdc
{
    /// @brief An error from a create/update/delete: its check's id, if it gave one.
    inline std::unexpected<Error> refused(const std::string &message)
    {
        if (message.starts_with("[STA-"))
            if (const std::size_t close = message.find(']'); close != std::string::npos)
            {
                std::string text = message.substr(close + 1);
                if (text.starts_with(' '))
                    text.erase(0, 1);
                return std::unexpected(Error{message.substr(1, close - 1), text});
            }
        return std::unexpected(Error{"STA-SDC-040", message});
    }

    inline le::StaRiseFall rise_fall(const ParsedArgs &args, std::string_view rise = "-rise", std::string_view fall = "-fall")
    {
        const bool r = args.has(rise), f = args.has(fall);
        return r == f ? le::StaRiseFall::BOTH : r ? le::StaRiseFall::RISE : le::StaRiseFall::FALL;
    }

    inline le::StaMinMax min_max(const ParsedArgs &args)
    {
        const bool mn = args.has("-min"), mx = args.has("-max");
        return mn == mx ? le::StaMinMax::BOTH : mn ? le::StaMinMax::MIN : le::StaMinMax::MAX;
    }

    inline le::StaSetupHold setup_hold(const ParsedArgs &args)
    {
        const bool s = args.has("-setup"), h = args.has("-hold");
        return s == h ? le::StaSetupHold::BOTH : s ? le::StaSetupHold::SETUP : le::StaSetupHold::HOLD;
    }

    inline Result<std::vector<ObjectRef>> take(SdcContext &context, const ParsedArgs &args, std::string_view name, KindSet kinds)
    {
        if (!args.has(name))
            return std::vector<ObjectRef>{};
        return objects(context, args.list(name), kinds);
    }

    inline Result<std::vector<std::string>> clock_names(SdcContext &context, const ParsedArgs &args, std::string_view name)
    {
        auto refs = take(context, args, name, {ObjectKind::clock});
        if (!refs)
            return std::unexpected(refs.error());
        return targets(context, *refs).clocks;
    }

    /// @brief Every constraint's mode, source and sequence.
    template <typename Data>
    Result<void> stamp(SdcContext &context, Data &data)
    {
        auto sequence = context.next_sequence();
        if (!sequence)
            return std::unexpected(sequence.error());
        data.mode = context.mode();
        data.source = context.source();
        data.sequence = static_cast<int>(*sequence);
        return {};
    }

    /// @brief Fills whichever target fields the class has.
    template <typename Data>
    void set_targets(Data &data, const Targets &t)
    {
        if constexpr (requires { data.clocks; })
            data.clocks = t.clocks;
        if constexpr (requires { data.pins; })
            data.pins = t.pins;
        if constexpr (requires { data.ports; })
            data.ports = t.ports;
        if constexpr (requires { data.cells; })
            data.cells = t.cells;
        if constexpr (requires { data.nets; })
            data.nets = t.nets;
        if constexpr (requires { data.lib_cells; })
            data.lib_cells = t.lib_cells;
        if constexpr (requires { data.lib_pins; })
            data.lib_pins = t.lib_pins;
        data.objects = t.objects;
    }

    template <typename Data>
    bool same_targets(const Data &a, const Data &b)
    {
        if constexpr (requires { a.clocks; })
            if (a.clocks != b.clocks)
                return false;
        return a.objects == b.objects;
    }

    /// @brief How `objects` says a constraint is the whole design's.
    inline constexpr std::string_view current_design = "[current_design]";

    /// @brief Calls fn(member pointer) for each of the class's object fields, in
    /// the order Targets::objects names what they hold.
    template <typename Data, typename Fn>
    void each_target_field(Fn fn)
    {
        if constexpr (requires { &Data::clocks; })
            fn(&Data::clocks);
        if constexpr (requires { &Data::pins; })
            fn(&Data::pins);
        if constexpr (requires { &Data::ports; })
            fn(&Data::ports);
        if constexpr (requires { &Data::cells; })
            fn(&Data::cells);
        if constexpr (requires { &Data::nets; })
            fn(&Data::nets);
        if constexpr (requires { &Data::lib_cells; })
            fn(&Data::lib_cells);
        if constexpr (requires { &Data::lib_pins; })
            fn(&Data::lib_pins);
    }

    /// @brief Whether `objects` names each reference, in the fields' order, after
    /// `first` names of the design. An update_sta_* can change only one of them.
    template <typename Data>
    bool names_match(const Data &d, std::size_t &first)
    {
        first = !d.objects.empty() && d.objects.front() == current_design ? 1 : 0;
        std::size_t count = first;
        each_target_field<Data>([&](auto field) { count += (d.*field).size(); });
        return d.objects.size() == count;
    }

    /// @brief Whether a constraint's reference still names an object. The
    /// database makes no object with one that doesn't.
    inline bool exists(const le::Root &, const std::string &) { return true; }
    inline bool exists(const le::Root &root, le::PortId port) { return root.get_port(port) != nullptr; }
    template <typename Id>
    bool exists(const le::Root &root, const le::OccurrenceOf<Id> &ref)
    {
        if (!std::ranges::all_of(ref.occurrence.path, [&](le::InstanceId i) { return root.get_instance(i) != nullptr; }))
            return false;
        if constexpr (std::is_same_v<Id, le::PinId>)
            return root.get_pin(ref.id) != nullptr;
        else if constexpr (std::is_same_v<Id, le::NetId>)
            return root.get_net(ref.id) != nullptr;
        else
            return root.get_instance(ref.id) != nullptr;
    }

    /// @brief Splits older constraints' objects into those a new one names too
    /// and the rest. Objects are the same by reference, so a renamed one still
    /// is; one that is gone is known by its name, as it may have been made again.
    template <typename Data>
    class TargetSplit
    {
    public:
        TargetSplit(const SdcContext &context, const Data &now) : root_(context.root()), now_(now), now_design_(is_design(now))
        {
            each_target_field<Data>([&](auto field) { std::ranges::sort(now_.*field); });
            std::ranges::sort(now_.objects);
        }

        /// @brief Fills `shared` and `rest` with `old` on those objects only;
        /// false, leaving them alone, when it shares none.
        bool operator()(const Data &old, Data &shared, Data &rest) const
        {
            std::size_t first = 0;
            const bool named = names_match(old, first);
            const bool design = now_design_ && is_design(old);
            bool any = design;
            std::vector<bool> hits;
            each_target_field<Data>(
                [&](auto field)
                {
                    for (const auto &ref : old.*field)
                    {
                        const bool hit = std::ranges::binary_search(now_.*field, ref) ||
                                         (named && names(old.objects[first + hits.size()]) && !exists(root_, ref));
                        hits.push_back(hit);
                        any = any || hit;
                    }
                });
            if (!any)
                return false;
            shared = rest = old;
            for (Data *part : {&shared, &rest})
            {
                each_target_field<Data>([&](auto field) { (part->*field).clear(); });
                part->objects.clear();
            }
            if (first)
                (design ? shared : rest).objects.emplace_back(current_design);
            std::size_t i = 0;
            each_target_field<Data>(
                [&](auto field)
                {
                    for (const auto &ref : old.*field)
                    {
                        Data &part = hits[i] ? shared : rest;
                        (part.*field).push_back(ref);
                        if (named)
                            part.objects.push_back(old.objects[first + i]);
                        ++i;
                    }
                });
            if (!named)
                for (std::size_t k = first; k < old.objects.size(); ++k)
                    (names(old.objects[k]) ? shared : rest).objects.push_back(old.objects[k]);
            return true;
        }

        /// @brief Whether a part of a split constraint has any objects.
        static bool empty(const Data &part)
        {
            bool none = part.objects.empty();
            each_target_field<Data>([&](auto field) { none = none && (part.*field).empty(); });
            return none;
        }

    private:
        const le::Root &root_;
        Data now_; // its lists sorted
        bool now_design_;

        // No objects at all is the design too.
        static bool is_design(const Data &d) { return empty(d) || std::ranges::find(d.objects, current_design) != d.objects.end(); }
        bool names(const std::string &name) const { return name != current_design && std::ranges::binary_search(now_.objects, name); }
    };

    /// @brief Takes the objects that are gone out of what is kept of an older
    /// constraint, reporting them; false when none are left.
    template <typename Data>
    bool keep_existing(SdcContext &context, Data &part)
    {
        std::size_t at = 0;
        const bool named = names_match(part, at);
        std::string gone;
        std::size_t count = 0;
        each_target_field<Data>(
            [&](auto field)
            {
                auto &refs = part.*field;
                std::size_t to = 0;
                for (std::size_t i = 0; i < refs.size(); ++i)
                    if (exists(context.root(), refs[i]))
                    {
                        if (to != i)
                            refs[to] = std::move(refs[i]);
                        ++to;
                        ++at;
                    }
                    else
                    {
                        if (named)
                        {
                            if (count < 5)
                                gone += (count ? ", " : "") + part.objects[at];
                            part.objects.erase(part.objects.begin() + static_cast<std::ptrdiff_t>(at));
                        }
                        ++count;
                    }
                refs.resize(to);
            });
        if constexpr (requires { part.reference_pin; })
            if (!exists(context.root(), part.reference_pin))
                part.reference_pin = {}; // reference_object still names it
        if (count)
            context.report("STA-SDC-060", util::Severity::warning,
                           std::format("an earlier constraint{} is dropped on {} object(s) that are no longer in the design{}{}",
                                       part.source.empty() ? "" : std::format(" ({})", part.source), count, gone.empty() ? "" : ": " + gone,
                                       !gone.empty() && count > 5 ? ", ..." : ""));
        return !TargetSplit<Data>::empty(part);
    }

    /// @brief The most objects one constraint keeps of a list a later command
    /// replaced a part of.
    inline constexpr std::size_t piece_size = 128;

    /// @brief `rest` as constraints of at most piece_size objects. Undo keeps
    /// what each command replaces, so a delay on every port and then one on each
    /// would otherwise take memory with the square of the ports.
    template <typename Data>
    std::vector<Data> pieces(Data rest)
    {
        std::size_t first = 0;
        std::vector<Data> out;
        if (!names_match(rest, first) || rest.objects.size() - first <= piece_size)
        {
            out.push_back(std::move(rest));
            return out;
        }
        const Data all = rest;
        each_target_field<Data>([&](auto field) { (rest.*field).clear(); });
        rest.objects.clear();
        std::size_t i = 0;
        each_target_field<Data>(
            [&](auto field)
            {
                for (const auto &ref : all.*field)
                {
                    if (i % piece_size == 0)
                        out.push_back(rest);
                    (out.back().*field).push_back(ref);
                    out.back().objects.push_back(all.objects[first + i++]);
                }
            });
        if (first)
            out.front().objects.insert(out.front().objects.begin(), std::string(current_design));
        return out;
    }

    /// @brief The (rise|fall) × (min|max) cases a setting covers, as bits:
    /// 1 rise-min, 2 rise-max, 4 fall-min, 8 fall-max.
    inline unsigned cover(le::StaRiseFall rf, le::StaMinMax mm)
    {
        const unsigned rows = rf == le::StaRiseFall::RISE ? 0b0011u : rf == le::StaRiseFall::FALL ? 0b1100u : 0b1111u;
        const unsigned cols = mm == le::StaMinMax::MIN ? 0b0101u : mm == le::StaMinMax::MAX ? 0b1010u : 0b1111u;
        return rows & cols;
    }

    /// @brief The fewest (rise/fall, min/max) settings covering `mask`.
    inline std::vector<std::pair<le::StaRiseFall, le::StaMinMax>> decompose(unsigned mask)
    {
        using RF = le::StaRiseFall;
        using MM = le::StaMinMax;
        std::vector<std::pair<RF, MM>> out;
        const std::pair<RF, MM> order[] = {{RF::BOTH, MM::BOTH}, {RF::RISE, MM::BOTH}, {RF::FALL, MM::BOTH}, {RF::BOTH, MM::MIN},
                                          {RF::BOTH, MM::MAX},  {RF::RISE, MM::MIN},  {RF::RISE, MM::MAX},  {RF::FALL, MM::MIN},
                                          {RF::FALL, MM::MAX}};
        for (const auto &[rf, mm] : order)
        {
            const unsigned c = cover(rf, mm);
            if ((mask & c) == c)
            {
                out.emplace_back(rf, mm);
                mask &= ~c;
            }
        }
        return out;
    }

    template <typename Data>
    unsigned cover_of(const Data &d)
    {
        le::StaRiseFall rf = le::StaRiseFall::BOTH;
        le::StaMinMax mm = le::StaMinMax::BOTH;
        if constexpr (requires { d.rf; })
            rf = d.rf;
        if constexpr (requires { d.min_max; })
            mm = d.min_max;
        return cover(rf, mm);
    }

    template <typename Data>
    void set_cover(Data &d, le::StaRiseFall rf, le::StaMinMax mm)
    {
        if constexpr (requires { d.rf; })
            d.rf = rf;
        if constexpr (requires { d.min_max; })
            d.min_max = mm;
    }

    // Words naming the current design (`[current_design]`, its name or
    // its token) apply design-wide: they are dropped, and `design` is set.
    inline std::vector<std::string> without_design(const SdcContext &context, const std::vector<std::string> &words, bool &design)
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

    inline Result<std::vector<ObjectRef>> objects_or_design(SdcContext &context, const ParsedArgs &args, std::string_view name, KindSet kinds,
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

    inline Result<std::vector<double>> times(const SdcContext &context, const std::vector<std::string> &words, std::string_view what)
    {
        const double scale = context.units().scale(util::Quantity::time);
        std::vector<double> out;
        for (const std::string &word : words)
        {
            double value = 0;
            auto [end, ec] = std::from_chars(word.data(), word.data() + word.size(), value);
            if (ec != std::errc() || end != word.data() + word.size())
                return fail("STA-SDC-005", std::format("{}: '{}' isn't a number", what, word));
            out.push_back(value * scale);
        }
        return out;
    }
}

// Replaces any of the mode's objects of the same class that `same(old, data)`
// says it supersedes, then creates `data`.
#define STA_PUT(snake, list, data, same)                                                                                         \
    [&]() -> Result<std::string> {                                                                                               \
        const auto listed = context.root().get_sta_mode_##list(context.mode());                                                  \
        const std::vector ids(listed.begin(), listed.end());                                                                     \
        for (auto id : ids)                                                                                                      \
            if (const auto *old = context.root().get_sta_##snake(id); old && same(*old, data))                                   \
                if (auto deleted = context.view().delete_sta_##snake(id); !deleted)                                             \
                    return refused(deleted.error());                                                                             \
        if (auto made = context.view().create_sta_##snake(data); !made)                                                          \
            return refused(made.error());                                                                                        \
        return std::string();                                                                                                    \
    }()

// As STA_PUT for a class with rise/fall and/or min/max: an older object that
// `same` matches loses only the cases the new one covers; what's left of it
// is kept as the fewest objects (with its own source and sequence).
#define STA_PUT_SPLIT(snake, list, data, same)                                                                                   \
    [&]() -> Result<std::string> {                                                                                               \
        const unsigned covered = ::sta::sdc::cover_of(data);                                                                     \
        const auto listed = context.root().get_sta_mode_##list(context.mode());                                                  \
        const std::vector ids(listed.begin(), listed.end());                                                                     \
        for (auto id : ids)                                                                                                      \
        {                                                                                                                        \
            const auto *found = context.root().get_sta_##snake(id);                                                              \
            if (!found || !same(*found, data))                                                                                   \
                continue;                                                                                                        \
            auto rest = *found;                                                                                                  \
            const unsigned had = ::sta::sdc::cover_of(rest);                                                                     \
            if (!(had & covered))                                                                                                \
                continue;                                                                                                        \
            if (auto deleted = context.view().delete_sta_##snake(id); !deleted)                                                 \
                return refused(deleted.error());                                                                                 \
            if (!(had & ~covered) || !::sta::sdc::keep_existing(context, rest))                                                  \
                continue;                                                                                                        \
            for (const auto &[rf_, mm_] : ::sta::sdc::decompose(had & ~covered))                                                 \
            {                                                                                                                    \
                ::sta::sdc::set_cover(rest, rf_, mm_);                                                                           \
                if (auto made = context.view().create_sta_##snake(rest); !made)                                                  \
                    return refused(made.error());                                                                                \
            }                                                                                                                    \
        }                                                                                                                        \
        if (auto made = context.view().create_sta_##snake(data); !made)                                                          \
            return refused(made.error());                                                                                        \
        return std::string();                                                                                                    \
    }()

// As STA_PUT_SPLIT, object by object: an older constraint with the same options
// (`same` compares no objects) loses the new one's cases on the objects both
// name, and keeps its others. For the classes whose constraints add up when
// they overlap; for the others the later one wins on each object anyway.
#define STA_PUT_EACH(snake, list, data, same)                                                                                    \
    [&]() -> Result<std::string> {                                                                                               \
        const ::sta::sdc::TargetSplit split(context, data);                                                                      \
        const unsigned covered = ::sta::sdc::cover_of(data);                                                                     \
        const auto listed = context.root().get_sta_mode_##list(context.mode());                                                  \
        const std::vector ids(listed.begin(), listed.end());                                                                     \
        for (auto id : ids)                                                                                                      \
        {                                                                                                                        \
            const auto *old = context.root().get_sta_##snake(id);                                                                \
            if (!old || !same(*old, data))                                                                                       \
                continue;                                                                                                        \
            const unsigned had = ::sta::sdc::cover_of(*old);                                                                     \
            std::remove_cvref_t<decltype(data)> shared, rest;                                                                    \
            if (!(had & covered) || !split(*old, shared, rest))                                                                  \
                continue;                                                                                                        \
            if (auto deleted = context.view().delete_sta_##snake(id); !deleted)                                                 \
                return refused(deleted.error());                                                                                 \
            if (::sta::sdc::keep_existing(context, rest))                                                                        \
                for (const auto &piece : ::sta::sdc::pieces(std::move(rest)))                                                    \
                    if (auto made = context.view().create_sta_##snake(piece); !made)                                             \
                        return refused(made.error());                                                                            \
            if (!(had & ~covered) || !::sta::sdc::keep_existing(context, shared))                                                \
                continue;                                                                                                        \
            for (const auto &[rf_, mm_] : ::sta::sdc::decompose(had & ~covered))                                                 \
            {                                                                                                                    \
                ::sta::sdc::set_cover(shared, rf_, mm_);                                                                         \
                if (auto made = context.view().create_sta_##snake(shared); !made)                                                \
                    return refused(made.error());                                                                                \
            }                                                                                                                    \
        }                                                                                                                        \
        if (auto made = context.view().create_sta_##snake(data); !made)                                                          \
            return refused(made.error());                                                                                        \
        return std::string();                                                                                                    \
    }()
