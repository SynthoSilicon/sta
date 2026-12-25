// SWIG-facing C functions for timing (plan §5.8.10, §5.13.2):
// sta_update_timing, sta_paths, sta_crosstalk_nets, sta_limits, sta_clock_pulses and sta_audit.
// Built into the le_tcl module only.

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/audit.hpp"
#include "report/crosstalk.hpp"
#include "report/glitches.hpp"
#include "report/limits.hpp"
#include "report/paths.hpp"
#include "report/pulses.hpp"
#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

namespace
{
    // Makes the default scenario when there is none.
    sta::Result<void> ensure_scenarios(le::ext::ExtensionContext &ctx, const char *command)
    {
        {
            le::ext::ReadView view = ctx.read();
            if (!sta::model::scenarios(view.root()).empty())
                return {};
        }
        le::ext::WriteView view = ctx.write(command);
        auto made = sta::model::ensure_scenarios(view);
        if (!made)
        {
            view.fail();
            return std::unexpected(made.error());
        }
        return {};
    }

    // "setup: worst slack 0.123, total negative 0, 0 of 12 endpoints violated"
    std::string line(const sta::search::Slacks &slacks, bool on, int mm, double unit)
    {
        const std::string_view name = mm == sta::delaycalc::late ? "setup" : "hold";
        if (!on)
            return std::format("{} is off", name);
        const sta::search::SlackSummary s = slacks.summary(mm);
        if (!s.endpoints)
            return std::format("{}: no endpoint is constrained", name);
        return std::format("{}: worst slack {:.4f}, total negative {:.4f}, {} of {} endpoint(s) violated", name, s.worst / unit, s.total_negative / unit,
                           s.violations, s.endpoints);
    }
}

int sta_update_timing_cmd(int full, const char *scenarios)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto names = sta::util::split_tcl_list(scenarios);
    if (!names)
        return sta::tcl::error(ctx, sta::model::describe(names.error()));
    if (auto made = ensure_scenarios(ctx, "sta_update_timing"); !made)
        return sta::tcl::error(ctx, sta::model::describe(made.error()));
    auto engine = sta::engine(ctx);
    le::ext::ReadView view = ctx.read();
    engine->sync_concurrency(view);
    const auto ids = sta::model::timed_scenarios(view.root(), *names);
    if (!ids)
        return sta::tcl::error(ctx, sta::model::describe(ids.error()));
    // Everything timing keeps hangs from the linked netlist.
    if (full)
        if (auto linked = engine->link(view); !linked)
            return sta::tcl::error(ctx, sta::model::describe(linked.error()));
    for (const le::StaScenarioId id : *ids)
    {
        const std::string &name = view.root().get_sta_scenario(id)->name;
        auto arrivals = engine->arrivals(view, id);
        if (!arrivals)
            return sta::tcl::error(ctx, std::format("scenario {}: {}", name, sta::model::describe(arrivals.error())));
        engine->messages().report("STA-SRC-018", sta::util::Severity::info,
                                  std::format("scenario {}: {} clock(s); data arrives at {} of {} pins", name, (*arrivals)->clocks().network().clocks().size(),
                                              (*arrivals)->reached(), (*arrivals)->graph().vertices().size()));
        auto slacks = engine->slacks(view, id);
        if (!slacks)
            return sta::tcl::error(ctx, std::format("scenario {}: {}", name, sta::model::describe(slacks.error())));
        const le::StaScenarioData &data = *view.root().get_sta_scenario(id);
        const double unit = sta::model::shown_unit(sta::util::Quantity::time, *view.root().get_sta_mode(data.mode), view.user_units());
        engine->messages().report("STA-SRC-025", sta::util::Severity::info,
                                  std::format("scenario {}: {}; {}", name, line(**slacks, data.setup, sta::delaycalc::late, unit),
                                              line(**slacks, data.hold, sta::delaycalc::early, unit)));
    }
    return 0;
}

namespace
{
    // Runs a report command: `report` gives its text for the command's arguments.
    int text_report(const char *command, decltype(sta::report::report_paths) &report, const char *args, const char *date)
    {
        le::ext::ExtensionContext ctx = sta::tcl::context();
        auto words = sta::util::split_tcl_list(args);
        if (!words)
            return sta::tcl::error(ctx, sta::model::describe(words.error()));
        if (auto made = ensure_scenarios(ctx, command); !made)
            return sta::tcl::error(ctx, sta::model::describe(made.error()));
        auto engine = sta::engine(ctx);
        sta::Result<std::string> text;
        {
            le::ext::ReadView view = ctx.read();
            engine->sync_concurrency(view);
            text = report(*engine, view, *words, date);
        }
        if (!text)
            return sta::tcl::error(ctx, sta::model::describe(text.error()));
        sta::tcl::result(ctx, std::move(*text));
        return 0;
    }
}

int sta_paths_cmd(const char *args, const char *date) { return text_report("sta_paths", sta::report::report_paths, args, date); }
int sta_crosstalk_nets_cmd(const char *args, const char *date) { return text_report("sta_crosstalk_nets", sta::report::crosstalk_nets, args, date); }
int sta_glitches_cmd(const char *args, const char *date) { return text_report("sta_glitches", sta::report::glitches, args, date); }
int sta_limits_cmd(const char *args, const char *date) { return text_report("sta_limits", sta::report::limits, args, date); }
int sta_clock_pulses_cmd(const char *args, const char *date) { return text_report("sta_clock_pulses", sta::report::pulses, args, date); }
int sta_audit_cmd(const char *args, const char *date) { return text_report("sta_audit", sta::report::audit, args, date); }
