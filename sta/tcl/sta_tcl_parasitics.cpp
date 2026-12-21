// SWIG-facing C functions for parasitics (plan §5.6.3): sta_read_spef and
// sta_write_spef.

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "parasitics/spef.hpp"
#include "sta_tcl_common.hpp"

#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

namespace
{
    // `rc_corner:NAME` or `NAME`.
    std::string corner_name(std::string_view text)
    {
        if (text.starts_with("rc_corner:"))
            text.remove_prefix(10);
        return std::string(text);
    }

    // The named corner; with no name, the only one.
    sta::Result<le::RcCornerId> pick_corner(const le::Root &root, std::string_view text)
    {
        const std::string name = corner_name(text);
        const auto ids = root.get_rc_corner_ids();
        if (name.empty())
        {
            if (ids.size() == 1)
                return ids.front();
            return sta::fail("STA-PAR-012", ids.empty() ? "there is no RC corner" : "there are several RC corners: give -rc_corner");
        }
        for (le::RcCornerId id : ids)
            if (root.get_rc_corner(id)->name == name)
                return id;
        return sta::fail("STA-PAR-012", std::format("there is no RC corner {}", name));
    }
}

int sta_read_spef_cmd(const char *file, const char *corner, double scale_res, double scale_cap, double scale_coupling, const char *path)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto engine = sta::engine(ctx);
    std::shared_ptr<const sta::netlist::FlatNetlist> netlist;
    sta::parasitics::spef::ImportOptions options;
    {
        le::ext::ReadView view = ctx.read();
        engine->sync_concurrency(view);
        auto linked = engine->netlist(view);
        if (!linked)
            return sta::tcl::error(ctx, sta::model::describe(linked.error()));
        netlist = *linked;
        options.corner = corner_name(corner);
        if (options.corner.empty())
        {
            const auto ids = view.root().get_rc_corner_ids();
            options.corner = ids.size() == 1 ? view.root().get_rc_corner(ids.front())->name : "default";
        }
    }
    for (double scale : {scale_res, scale_cap, scale_coupling})
        if (!(scale >= 0))
            return sta::tcl::error(ctx, std::format("[STA-PAR-005] a scale must be 0 or more, not {}", scale));
    options.scale_res = scale_res;
    options.scale_cap = scale_cap;
    options.scale_coupling = scale_coupling;
    options.path = path;
    options.source = std::format("spef:{}", file);
    // Parse with no lock held; the nets in parallel.
    auto parsed = sta::parasitics::spef::parse_file(file, &engine->executor());
    if (!parsed)
        return sta::tcl::error(ctx, sta::model::describe(parsed.error()));
    le::ext::WriteView view = ctx.write(std::format("sta_read_spef {}", file));
    auto imported = sta::parasitics::spef::import(view, *netlist, *parsed, options, &engine->messages());
    if (!imported)
    {
        view.fail();
        return sta::tcl::error(ctx, sta::model::describe(imported.error()));
    }
    engine->messages().report("STA-PAR-011", sta::util::Severity::info,
                              std::format("read {} nets into rc_corner:{} ({} new, {} replaced)", imported->created + imported->replaced,
                                          options.corner, imported->created, imported->replaced),
                              file);
    sta::tcl::result(ctx, view.format_token(le::ObjectId(imported->corner)));
    return 0;
}

int sta_write_spef_cmd(const char *file, const char *corner)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto engine = sta::engine(ctx);
    le::ext::ReadView view = ctx.read();
    auto linked = engine->netlist(view);
    if (!linked)
        return sta::tcl::error(ctx, sta::model::describe(linked.error()));
    auto picked = pick_corner(view.root(), corner);
    if (!picked)
        return sta::tcl::error(ctx, sta::model::describe(picked.error()));
    const std::string text = sta::parasitics::spef::write(view, **linked, *picked);
    std::ofstream out(file, std::ios::binary);
    if (!out || !(out << text))
        return sta::tcl::error(ctx, std::format("[STA-PAR-009] can't write {}", file));
    return 0;
}
