// Scenario commands (plan §5.5): sta_use_scenarios, sta_show_scenarios.

#include "sta_tcl_common.hpp"

#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "util/tcl_list.hpp"

#include <format>
#include <string>
#include <vector>

int sta_use_scenarios_cmd(const char *names)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto split = sta::util::split_tcl_list(names);
    if (!split)
        return sta::tcl::error(ctx, sta::model::describe(split.error()));
    std::vector<std::string> wanted;
    for (std::string name : *split)
    {
        constexpr std::string_view prefix = "sta_scenario:";
        if (name.starts_with(prefix))
            name.erase(0, prefix.size());
        wanted.push_back(std::move(name));
    }
    sta::Result<void> result;
    {
        le::ext::WriteView view = ctx.write(std::string("sta_use_scenarios ") + names);
        auto made = sta::model::ensure_scenarios(view);
        result = made ? sta::model::use_scenarios(view, wanted) : sta::Result<void>(std::unexpected(made.error()));
        if (!result)
            view.fail();
    }
    if (!result)
        return sta::tcl::error(ctx, sta::model::describe(result.error()));
    return 0;
}

int sta_show_scenarios_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    std::string text;
    {
        le::ext::ReadView view = ctx.read();
        text = sta::model::scenarios(view.root()).empty()
                   ? "No scenarios: timing makes the default scenario (mode default, corner default, every loaded library).\n"
                   : sta::model::show_scenarios(view.root());
    }
    sta::tcl::result(ctx, text);
    return 0;
}
