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
