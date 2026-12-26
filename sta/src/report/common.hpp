#pragma once
// What the report commands share: their first lines, and the options several of
// them take.

#include "model/analysis.hpp"
#include "sdc/args.hpp"
#include "util/error.hpp"
#include "util/units.hpp"

#include <le/extension.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <initializer_list>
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

    /// @brief The units a report of these scenarios is in: the first one's (model::shown_unit()).
    util::UserUnits shown_units(const le::ext::ReadView &view, std::span<const le::StaScenarioId> scenarios, std::initializer_list<util::Quantity> quantities);

    /// @brief What a list of checks is made for.
    struct CheckOptions
    {
        std::span<const le::StaScenarioId> scenarios;
        util::UserUnits units;
        int digits = 3;
        /// @brief The most rows of each kind; 0: only the numbers.
        std::size_t most = 10;
        /// @brief Rows for those that pass too.
        bool passing = false;
        /// @brief Names for the kinds that say what is checked, among other reports' kinds.
        bool full_names = false;
    };
    /// @brief One kind of check over the scenarios; a pin counts once, with its worst.
    struct KindSummary
    {
        std::string name;
        std::size_t failing = 0;
        std::size_t checked = 0;
        /// @brief The least slack, in `unit`; "-" where nothing is checked.
        std::string worst = "-";
        std::string unit;
    };
    /// @brief Checks as text: what sta_limits, sta_clock_pulses and sta_glitches print
    /// after their first lines, and sta_failures among others.
    struct CheckLists
    {
        std::vector<KindSummary> kinds;
        /// @brief What wasn't checked, each with an empty line after it.
        std::string notes;
        /// @brief A table for each kind with something to list.
        std::string tables;
        /// @brief The scenarios checked, and those that don't ask for these checks.
        std::vector<std::string> scenarios, off;

        std::size_t failing() const
        {
            std::size_t out = 0;
            for (const KindSummary &k : kinds)
                out += k.failing;
            return out;
        }
    };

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
