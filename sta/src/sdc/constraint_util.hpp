#pragma once
// Helpers SDC constraint commands share (STA-032…035): taking object
// arguments, stamping and filling constraint objects, and putting them in
// the mode so it holds the effective constraints (plan §5.4.4).

#include "sdc/command_table.hpp"
#include "netlist/flat_netlist.hpp"
#include "sdc/objects.hpp"

#include <bit>
#include <charconv>
#include <format>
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
            const auto old = *found;                                                                                             \
            const unsigned had = ::sta::sdc::cover_of(old);                                                                      \
            if (!(had & covered))                                                                                                \
                continue;                                                                                                        \
            if (auto deleted = context.view().delete_sta_##snake(id); !deleted)                                                 \
                return refused(deleted.error());                                                                                 \
            for (const auto &[rf_, mm_] : ::sta::sdc::decompose(had & ~covered))                                                 \
            {                                                                                                                    \
                auto rest = old;                                                                                                 \
                ::sta::sdc::set_cover(rest, rf_, mm_);                                                                           \
                if (auto made = context.view().create_sta_##snake(rest); !made)                                                  \
                    return refused(made.error());                                                                                \
            }                                                                                                                    \
        }                                                                                                                        \
        if (auto made = context.view().create_sta_##snake(data); !made)                                                          \
            return refused(made.error());                                                                                        \
        return std::string();                                                                                                    \
    }()
