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
#include "results/snapshot.hpp"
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
}

int sta_update_timing_cmd(const char *args)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto words = sta::util::split_tcl_list(args);
    if (!words)
        return sta::tcl::error(ctx, sta::model::describe(words.error()));
    if (auto made = ensure_scenarios(ctx, "sta_update_timing"); !made)
        return sta::tcl::error(ctx, sta::model::describe(made.error()));
    const auto snapshot = sta::results::update_timing(ctx, *sta::engine(ctx), *words);
    if (!snapshot)
        return sta::tcl::error(ctx, sta::model::describe(snapshot.error()));
    sta::tcl::result(ctx, snapshot->valid() ? ctx.read().format_token(*snapshot) : std::string());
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
        // Stored paths are there already, whatever the scenarios.
        if (&report != &sta::report::report_paths || !sta::report::stored_paths_asked(*words))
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
