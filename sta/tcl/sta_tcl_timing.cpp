// SWIG-facing C functions for timing (plan §5.8.10): sta_update_timing. Built
// into the le_tcl module only.

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

namespace
{
    // The scenarios to time: the active ones, or those named (which must be).
    sta::Result<std::vector<le::StaScenarioId>> wanted(const le::Root &root, const std::vector<std::string> &names)
    {
        std::vector<le::StaScenarioId> active = sta::model::active_scenarios(root);
        if (names.empty())
        {
            if (active.empty())
                return sta::fail("STA-SCN-009", "no scenario is active: use sta_set_active_scenarios");
            return active;
        }
        std::vector<le::StaScenarioId> out;
        for (const std::string &name : names)
        {
            constexpr std::string_view prefix = "sta_scenario:";
            const std::string_view plain = name.starts_with(prefix) ? std::string_view(name).substr(prefix.size()) : std::string_view(name);
            const auto id = sta::model::find_scenario(root, plain);
            if (!id)
                return sta::fail("STA-SCN-005", std::format("there is no scenario {}", plain));
            if (std::ranges::find(active, *id) == active.end())
                return sta::fail("STA-SCN-009", std::format("scenario {} isn't active: use sta_set_active_scenarios", plain));
            if (std::ranges::find(out, *id) == out.end())
                out.push_back(*id);
        }
        return out;
    }
}

int sta_update_timing_cmd(int full, const char *scenarios)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto names = sta::util::split_tcl_list(scenarios);
    if (!names)
        return sta::tcl::error(ctx, sta::model::describe(names.error()));
    bool none = false;
    {
        le::ext::ReadView view = ctx.read();
        none = sta::model::scenarios(view.root()).empty();
    }
    if (none)
    {
        sta::Result<std::vector<le::StaScenarioId>> made;
        {
            le::ext::WriteView view = ctx.write("sta_update_timing");
            made = sta::model::ensure_scenarios(view);
            if (!made)
                view.fail();
        }
        if (!made)
            return sta::tcl::error(ctx, sta::model::describe(made.error()));
    }
    auto engine = sta::engine(ctx);
    le::ext::ReadView view = ctx.read();
    engine->sync_concurrency(view);
    const auto ids = wanted(view.root(), *names);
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
    }
    return 0;
}
