#include "sdc/args.hpp"

#include "util/tcl_list.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace sta::sdc
{
    bool ParsedArgs::has(std::string_view name) const { return get(name) != nullptr; }

    const ArgValue *ParsedArgs::get(std::string_view name) const
    {
        for (auto it = values_.rbegin(); it != values_.rend(); ++it)
            if (it->first == name)
                return &it->second;
        return nullptr;
    }

    std::vector<const ArgValue *> ParsedArgs::all(std::string_view name) const
    {
        std::vector<const ArgValue *> out;
        for (const auto &[key, value] : values_)
            if (key == name)
                out.push_back(&value);
        return out;
    }

    std::vector<std::pair<std::string_view, const ArgValue *>> ParsedArgs::all_of(std::initializer_list<std::string_view> names) const
    {
        std::vector<std::pair<std::string_view, const ArgValue *>> out;
        for (const auto &[key, value] : values_)
            if (std::ranges::find(names, std::string_view(key)) != names.end())
                out.emplace_back(key, &value);
        return out;
    }

    std::string ParsedArgs::text(std::string_view name, std::string fallback) const
    {
        const ArgValue *value = get(name);
        return value ? value->text : fallback;
    }

    double ParsedArgs::number(std::string_view name, double fallback) const
    {
        const ArgValue *value = get(name);
        return value ? value->number : fallback;
    }

    std::int64_t ParsedArgs::integer(std::string_view name, std::int64_t fallback) const
    {
        const ArgValue *value = get(name);
        return value ? value->integer : fallback;
    }

    std::vector<std::string> ParsedArgs::list(std::string_view name) const
    {
        const ArgValue *value = get(name);
        return value ? value->list : std::vector<std::string>{};
    }

    int compare_versions(std::string_view a, std::string_view b)
    {
        auto part = [](std::string_view &text)
        {
            int value = 0;
            auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            (void)ec;
            text.remove_prefix(static_cast<std::size_t>(end - text.data()));
            if (!text.empty() && text.front() == '.')
                text.remove_prefix(1);
            return value;
        };
        while (!a.empty() || !b.empty())
        {
            const int x = part(a), y = part(b);
            if (x != y)
                return x < y ? -1 : 1;
        }
        return 0;
    }

    namespace
    {
        std::optional<double> to_double(std::string_view text)
        {
            double value = 0;
            auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc{} || end != text.data() + text.size() || !std::isfinite(value))
                return std::nullopt;
            return value;
        }

        std::optional<std::int64_t> to_integer(std::string_view text)
        {
            std::int64_t value = 0;
            auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc{} || end != text.data() + text.size())
                return std::nullopt;
            return value;
        }

        bool looks_like_number(std::string_view word) { return word.size() > 1 && word[0] == '-' && to_double(word).has_value(); }

        Result<ArgValue> convert(std::string_view command, std::string_view name, ArgType type, const std::optional<util::Quantity> &unit,
                                 const std::string &word, const util::UserUnits &units)
        {
            ArgValue value{.text = word};
            switch (type)
            {
            case ArgType::flag:
            case ArgType::string:
                break;
            case ArgType::real:
            {
                auto number = to_double(word);
                if (!number)
                    return fail("STA-SDC-005", std::format("{} {}: '{}' isn't a number", command, name, word));
                value.number = unit ? units.to_si(*unit, *number) : *number;
                break;
            }
            case ArgType::integer:
            {
                auto number = to_integer(word);
                if (!number)
                    return fail("STA-SDC-005", std::format("{} {}: '{}' isn't an integer", command, name, word));
                value.integer = *number;
                value.number = static_cast<double>(*number);
                break;
            }
            case ArgType::list:
            case ArgType::objects:
            {
                auto list = util::split_tcl_list(word);
                if (!list)
                    return fail("STA-SDC-005", std::format("{} {}: '{}' isn't a well-formed list", command, name, word));
                value.list = std::move(*list);
                break;
            }
            }
            return value;
        }
    }

    Result<ParsedArgs> parse(const ArgSpec &spec, std::span<const std::string> words, const util::UserUnits &units,
                             std::string_view sdc_version)
    {
        ParsedArgs parsed;
        const std::string command = words.empty() ? std::string() : words[0];
        std::size_t positional = 0;
        for (std::size_t i = 1; i < words.size(); ++i)
        {
            const std::string &word = words[i];
            const bool dash = word.size() > 1 && word[0] == '-';
            const FlagSpec *flag = nullptr;
            if (dash)
            {
                // An exact name, else the only flag it's a prefix of.
                std::vector<const FlagSpec *> matches;
                for (const FlagSpec &candidate : spec.flags)
                {
                    if (candidate.name == word)
                    {
                        matches = {&candidate};
                        break;
                    }
                    if (candidate.name.starts_with(word))
                        matches.push_back(&candidate);
                }
                if (matches.size() > 1)
                {
                    std::string names;
                    for (const FlagSpec *match : matches)
                        names += " " + match->name;
                    return fail("STA-SDC-003", std::format("{}: {} is ambiguous:{}", command, word, names));
                }
                if (matches.size() == 1)
                    flag = matches[0];
                else if (!looks_like_number(word))
                    return fail("STA-SDC-002", std::format("{}: unknown option {}", command, word));
            }
            if (flag)
            {
                if (!flag->repeatable && parsed.has(flag->name))
                    return fail("STA-SDC-009", std::format("{}: {} is given twice", command, flag->name));
                if (!flag->since.empty() && compare_versions(sdc_version, flag->since) < 0)
                    parsed.warnings_.push_back(Error{"STA-SDC-010", std::format("{}: {} is new in SDC {}; the file declares sdc_version {}", command,
                                                                                flag->name, flag->since, sdc_version)});
                if (flag->type == ArgType::flag)
                {
                    parsed.values_.emplace_back(flag->name, ArgValue{.text = "1", .number = 1, .integer = 1});
                    continue;
                }
                if (i + 1 >= words.size())
                    return fail("STA-SDC-004", std::format("{}: {} needs a value", command, flag->name));
                auto value = convert(command, flag->name, flag->type, flag->unit, words[++i], units);
                if (!value)
                    return std::unexpected(value.error());
                parsed.values_.emplace_back(flag->name, std::move(*value));
                continue;
            }
            // A positional argument (a negative number lands here too).
            if (positional >= spec.positionals.size())
                return fail("STA-SDC-008", std::format("{}: unexpected argument '{}'", command, word));
            const PositionalSpec &target = spec.positionals[positional];
            auto value = convert(command, target.name, target.type, target.unit, word, units);
            if (!value)
                return std::unexpected(value.error());
            if (target.rest)
            {
                // Every remaining word joins this one (as list items).
                ArgValue *existing = nullptr;
                for (auto &[key, v] : parsed.values_)
                    if (key == target.name)
                        existing = &v;
                if (existing)
                {
                    existing->list.insert(existing->list.end(), value->list.begin(), value->list.end());
                    if (value->list.empty() && target.type != ArgType::list && target.type != ArgType::objects)
                        existing->list.push_back(word);
                    existing->text += " " + word;
                    continue;
                }
                if (target.type != ArgType::list && target.type != ArgType::objects)
                    value->list = {word};
                parsed.values_.emplace_back(target.name, std::move(*value));
                continue;
            }
            parsed.values_.emplace_back(target.name, std::move(*value));
            ++positional;
        }

        for (const FlagSpec &flag : spec.flags)
            if (flag.required && !parsed.has(flag.name))
                return fail("STA-SDC-006", std::format("{}: {} is required", command, flag.name));
        for (const PositionalSpec &arg : spec.positionals)
            if (arg.required && !parsed.has(arg.name))
                return fail("STA-SDC-006", std::format("{}: missing argument {}", command, arg.name));
        for (const auto &group : spec.exclusive)
        {
            std::vector<std::string> given;
            for (const std::string &name : group)
                if (parsed.has(name))
                    given.push_back(name);
            if (given.size() > 1)
                return fail("STA-SDC-007", std::format("{}: {} and {} can't be used together", command, given[0], given[1]));
        }
        return parsed;
    }
}
