#include "report/common.hpp"

#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/version.hpp"
#include "util/tcl_list.hpp"

namespace sta::report
{
    std::string joined(std::span<const std::string> names)
    {
        std::string out;
        for (const std::string &n : names)
            out += (out.empty() ? "" : ", ") + n;
        return out;
    }

    std::string header(const std::string &command, std::span<const std::string> args, const std::string &design, std::span<const std::string> scenarios,
                       const std::string &units, const std::string &date)
    {
        std::string out = command;
        if (!args.empty())
            out += " " + util::join_tcl_list({args.begin(), args.end()});
        return out + std::format("\nDesign {}, scenario{} {}{}{}\nsta {}, {}\n", design, scenarios.size() > 1 ? "s" : "", joined(scenarios), units.empty() ? "" : ", ", units,
                                 version, date);
    }

    Result<sdc::ParsedArgs> parse(const sdc::ArgSpec &spec, const std::string &command, std::span<const std::string> args)
    {
        std::vector<std::string> words{command};
        words.insert(words.end(), args.begin(), args.end());
        return sdc::parse(spec, words, util::UserUnits());
    }

    Result<std::vector<le::StaScenarioId>> scenarios(const le::Root &root, const sdc::ParsedArgs &args)
    {
        if (args.has("-scenarios") && args.list("-scenarios").empty())
            return fail("STA-RPT-001", "-scenarios is empty");
        return model::timed_scenarios(root, args.list("-scenarios"));
    }

    util::UserUnits shown_units(const le::ext::ReadView &view, std::span<const le::StaScenarioId> scenarios, std::initializer_list<util::Quantity> quantities)
    {
        const le::Root &root = view.root();
        const le::StaModeData &mode = *root.get_sta_mode(root.get_sta_scenario(scenarios.front())->mode);
        util::UserUnits units;
        for (const util::Quantity q : quantities)
            units.set_scale(q, model::shown_unit(q, mode, view.user_units()));
        return units;
    }

    Result<std::size_t> count(const sdc::ParsedArgs &args, const char *flag, std::int64_t fallback, std::int64_t least)
    {
        const std::int64_t n = args.integer(flag, fallback);
        if (n < least)
            return fail("STA-RPT-001", std::format("{} {}: expected {} or more", flag, n, least));
        return static_cast<std::size_t>(n);
    }

    Result<int> digits(const sdc::ParsedArgs &args, const le::StaAnalysisData &options)
    {
        const std::int64_t n = args.integer("-digits", options.report_significant_digits);
        if (n < 0 || n > 15)
            return fail("STA-RPT-001", std::format("-digits {}: expected 0 to 15", n));
        return static_cast<int>(n);
    }
}
