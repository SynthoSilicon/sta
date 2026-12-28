#pragma once
// Which paths a command is asked for: the options that sta_paths and
// sta_run share.

#include "engine/engine.hpp"
#include "netlist/flat_netlist.hpp"
#include "sdc/args.hpp"
#include "sdc/compiled.hpp"
#include "search/paths.hpp"
#include "search/point_set.hpp"
#include "search/slacks.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sta::report
{
    /// @brief -from, -through, -to and their -rise_ and -fall_ forms, -in_group,
    /// -scenarios, -check, -count, -per_endpoint, -slack_below, -distinct_routes and -path_recalc.
    void add_selection_flags(sdc::ArgSpec &spec);

    struct Checks
    {
        bool setup = true, hold = false;
        std::uint8_t pulses = 0; // search::pulse_bit()s
        bool unconstrained = false; // paths that nothing checks
    };
    /// @brief What -check can ask for: setup and hold; the clocks' own checks (pulse_width, period,
    /// skew) as well; and unconstrained paths too.
    enum class CheckChoice
    {
        paths,
        clocks,
        unconstrained,
    };
    /// @brief -check, or `fallback` without it.
    Result<Checks> checks(const sdc::ParsedArgs &args, Checks fallback, CheckChoice choice);

    /// @brief -path_recalc, or the option path_recalc without it.
    Result<le::StaPathRecalc> path_recalc(const sdc::ParsedArgs &args, const le::StaAnalysisData &options);
    /// @brief Which of a scenario's paths a query is to time again, with their own crosstalk where it has any. To
    /// use the query only while `view` is there.
    Result<void> set_recalc(search::PathQuery &query, le::StaPathRecalc recalc, const le::StaAnalysisData &options, Engine &engine, const le::ReadView &view, le::StaScenarioId scenario);

    /// @brief What a -from, -through or -to names, in any mode.
    struct Named
    {
        sdc::CompiledTargets targets;
        // Clocks of one mode only, from tokens.
        std::vector<std::pair<le::StaModeId, std::string>> mode_clocks;
        le::StaRiseFall rf = le::StaRiseFall::BOTH;

        search::PointSet in(const search::ClockNetwork &network, le::StaModeId mode) const
        {
            sdc::CompiledTargets t = targets;
            for (const auto &[m, name] : mode_clocks)
                if (m == mode)
                    t.clocks.push_back(name);
            return search::PointSet::of(network, t, rf);
        }
    };

    /// @brief The objects an option `flag` names, by name or token: clocks of the scenarios'
    /// modes, ports, pins and cells; with `through`, nets rather than clocks (STA-RPT-003).
    Result<Named> name_objects(const le::ext::ReadView &view, const netlist::FlatNetlist &netlist, std::span<const le::StaScenarioId> scenarios, std::string_view flag,
                               const std::vector<std::string> &words, bool through);

    /// @brief What -from, -through, -to and -in_group choose.
    class PathSelection
    {
    public:
        /// @brief Errors: an object that isn't one to start, pass or end at (STA-RPT-003),
        /// and an empty -in_group (STA-RPT-001).
        static Result<PathSelection> of(const le::ext::ReadView &view, const netlist::FlatNetlist &netlist, std::span<const le::StaScenarioId> scenarios,
                                         const sdc::ParsedArgs &args);
        /// @brief An error for a path group that none of the scenarios has (STA-RPT-004).
        Result<void> check_groups(std::span<const std::shared_ptr<const search::Slacks>> scenarios) const;
        /// @brief Puts it into the query of a scenario. False when none of the groups is
        /// in that scenario, so that it has no path.
        bool narrow(search::PathQuery &query, const search::Slacks &slacks, le::StaModeId mode) const;

    private:
        std::optional<Named> from_, to_;
        std::vector<Named> through_;
        std::set<std::string> groups_;
    };
}
