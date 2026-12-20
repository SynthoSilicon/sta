// SWIG-facing C functions for the netlist (plan §5.2): sta_link. Built into
// the le_tcl module only.

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "sta_tcl_common.hpp"

#include <format>
#include <string>

int sta_link_cmd(const char *top, int allow_black_boxes)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto engine = sta::engine(ctx);
    // What to link is a user input, saved with the design (plan §4.4).
    {
        le::ext::WriteView view = ctx.write(std::format("sta_link{}{}", *top ? std::string(" -top ") + top : "",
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
