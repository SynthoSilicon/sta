#pragma once
// What the report commands share: their first lines, and the options several of
// them take.

#include "model/analysis.hpp"
#include "sdc/args.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sta::report
{
    /// @brief "a, b, c".
    std::string joined(std::span<const std::string> names);

    /// @brief The command as given, the design and the scenarios (`units`, such as
    /// "times in ns", after them), and STA's version with `date`.
    std::string header(const std::string &command, std::span<const std::string> args, const std::string &design, std::span<const std::string> scenarios,
                       const std::string &units, const std::string &date);

    /// @brief `args` without the command's name, parsed (STA-SDC-002...009).
    Result<sdc::ParsedArgs> parse(const sdc::ArgSpec &spec, const std::string &command, std::span<const std::string> args);

    /// @brief -scenarios: those named, or the active ones. An empty list is
    /// STA-RPT-001.
    Result<std::vector<le::StaScenarioId>> scenarios(const le::Root &root, const sdc::ParsedArgs &args);
    /// @brief An integer option of at least `least` (STA-RPT-001).
    Result<std::size_t> count(const sdc::ParsedArgs &args, const char *flag, std::int64_t fallback, std::int64_t least = 1);
    /// @brief -digits, or the option report_significant_digits.
    Result<int> digits(const sdc::ParsedArgs &args, const le::StaAnalysisData &options);

    /// @brief A check with where its scenario is among the report's.
    template <typename Check>
    struct WorstCheck
    {
        std::size_t scenario;
        Check check;
    };
    /// @brief Adds a scenario's checks of one kind to `worst`, which keeps the one with
    /// the least slack at each pin, and the first of equals. Both are in pin order.
    template <typename Check, typename Kind>
    void keep_worst(std::vector<WorstCheck<Check>> &worst, std::size_t scenario, const std::vector<Check> &checks, Kind kind)
    {
        std::vector<WorstCheck<Check>> merged;
        auto old = worst.begin();
        for (const Check &c : checks)
        {
            if (c.kind != kind)
                continue;
            for (; old != worst.end() && old->check.pin < c.pin; ++old)
                merged.push_back(*old);
            const bool both = old != worst.end() && old->check.pin == c.pin;
            merged.push_back(both && old->check.slack() <= c.slack() ? *old : WorstCheck<Check>{scenario, c});
            old += both;
        }
        merged.insert(merged.end(), old, worst.end());
        worst = std::move(merged);
    }

    /// @brief Which of `names` a list option has: none without it.
    template <std::size_t N>
    Result<std::array<bool, N>> chosen(const sdc::ParsedArgs &args, const char *flag, const std::array<const char *, N> &names)
    {
        std::array<bool, N> out{};
        if (!args.has(flag))
            return out;
        std::string all;
        for (const char *name : names)
            all += (all.empty() ? "" : ", ") + std::string(name);
        if (args.list(flag).empty())
            return fail("STA-RPT-001", std::format("{} is empty: expected any of {}", flag, all));
        for (const std::string &word : args.list(flag))
        {
            const auto at = std::ranges::find(names, word);
            if (at == names.end())
                return fail("STA-RPT-001", std::format("{} {}: expected any of {}", flag, word, all));
            out[static_cast<std::size_t>(at - names.begin())] = true;
        }
        return out;
    }
}
