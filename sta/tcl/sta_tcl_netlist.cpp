// SWIG-facing C functions for the netlist (plan §5.2): sta_bind and sta_supplies. Built into
// the le_tcl module only.

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "report/supplies.hpp"
#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <format>
#include <string>

int sta_bind_cmd(const char *top, int allow_black_boxes)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto engine = sta::engine(ctx);
    // What to link is a user input, saved with the design (plan §4.4).
    {
        le::ext::WriteView view = ctx.write(std::format("sta_bind{}{}", *top ? std::string(" -top ") + top : "",
                                                        allow_black_boxes ? " -allow_black_boxes" : ""));
        le::DesignId design;
        if (*top)
        {
            auto resolved = view.resolve_token<le::DesignId>(top);
            if (!resolved)
            {
                view.fail();
                return sta::tcl::error(ctx, std::format("[STA-LNK-001] -top: {}", resolved.error()));
            }
            design = *resolved;
        }
        if (auto set = sta::model::set_link(view, design, allow_black_boxes != 0); !set)
        {
            view.fail();
            return sta::tcl::error(ctx, sta::model::describe(set.error()));
        }
    }
    le::ext::ReadView view = ctx.read();
    engine->sync_concurrency(view);
    auto linked = engine->link(view);
    if (!linked)
        return sta::tcl::error(ctx, sta::model::describe(linked.error()));
    const sta::netlist::FlatNetlist &netlist = **linked;
    const sta::netlist::NetlistStats stats = netlist.stats();
    engine->messages().report("STA-LNK-010", sta::util::Severity::info,
                              std::format("linked {}: {} leaf instances ({} black boxes), {} hierarchical, {} pins, {} ports, {} nets",
                                          netlist.top_name(), stats.instances, stats.black_boxes, stats.hier_instances, stats.pins,
                                          stats.ports, stats.nets));
    sta::tcl::result(ctx, view.format_token(le::ObjectId(netlist.top())));
    return 0;
}

int sta_supplies_cmd(const char *args)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    const auto words = sta::util::split_tcl_list(args);
    if (!words)
        return sta::tcl::error(ctx, sta::model::describe(words.error()));
    auto text = sta::report::supplies_command(ctx, *sta::engine(ctx), *words);
    if (!text)
        return sta::tcl::error(ctx, sta::model::describe(text.error()));
    sta::tcl::result(ctx, std::move(*text));
    return 0;
}
