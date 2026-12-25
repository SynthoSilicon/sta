// SWIG-facing C functions for SDC (plan §5.4.1): the command table's names
// for the mode interpreters, running one command, and opening and closing a
// file's read. Built into the le_tcl module only.

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "netlist/flat_netlist.hpp"
#include "sdc/command_table.hpp"
#include "sdc/writer.hpp"

#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <format>
#include <fstream>
#include <string>

int sta_sdc_begin_cmd(const char *mode)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto engine = sta::engine(ctx);
    // Link first, so commands never need a view on the netlist while their
    // write is open. No design yet is fine: only object queries need one.
    {
        le::ext::ReadView view = ctx.read();
        const le::Root &root = view.root();
        const bool has_top = root.get_design(sta::model::options(root).top) ||
                             sta::netlist::default_top(root, view.current_layout(), view.current_schematic()).valid();
        if (has_top)
        {
            engine->sync_concurrency(view);
            if (auto linked = engine->netlist(view); !linked)
                return sta::tcl::error(ctx, sta::model::describe(linked.error()));
        }
    }
    le::ext::WriteView view = ctx.write(std::string("sdc mode ") + mode);
    if (auto made = sta::model::ensure_mode(view, mode); !made)
    {
        view.fail();
        return sta::tcl::error(ctx, sta::model::describe(made.error()));
    }
    return 0;
}

const char *sta_sdc_command_names_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    return sta::tcl::result(ctx, sta::util::join_tcl_list(sta::sdc::sdc_commands().names()));
}

int sta_sdc_exec_cmd(const char *mode, const char *source, const char *version, int continue_on_error, const char *cmdline)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto engine = sta::engine(ctx);
    sta::Result<std::string> result = std::string();
    {
        le::ext::WriteView view = ctx.write(std::string("sdc ") + cmdline);
        const auto id = sta::model::find_mode(view.root(), mode);
        if (!id)
        {
            view.fail();
            return sta::tcl::error(ctx, std::format("[STA-SDC-018] there is no mode {}", mode));
        }
        sta::sdc::SdcContext context(view, *id, engine->linked_netlist(), &engine->messages(), source);
        if (*version)
            context.set_sdc_version(version);
        context.set_libraries(engine->libraries(view.root()));
        context.set_leaf_cells(engine->linked_cells());
        context.set_graph([&engine] { return engine->linked_graph(); });
        result = sta::sdc::exec(sta::sdc::sdc_commands(), context, std::string_view(cmdline));
        if (!result)
            view.fail();
    }
    if (!result)
    {
        // A command that isn't SDC's stops the file whatever was asked: the
        // file isn't SDC, and what the command would have done is missing.
        if (continue_on_error && result.error().id != "STA-SDC-001")
        {
            engine->messages().report("STA-SDC-017", sta::util::Severity::warning,
                                      std::format("{} (skipped)", sta::model::describe(result.error())), source);
            sta::tcl::result(ctx, "");
            return 0;
        }
        return sta::tcl::error(ctx, sta::model::describe(result.error()));
    }
    sta::tcl::result(ctx, std::move(*result));
    return 0;
}

int sta_sdc_end_cmd(const char *mode, const char *file, const char *version)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto engine = sta::engine(ctx);
    le::ext::WriteView view = ctx.write(std::string("sdc mode ") + mode);
    const auto id = sta::model::find_mode(view.root(), mode);
    if (!id)
    {
        view.fail();
        return sta::tcl::error(ctx, std::format("[STA-SDC-018] there is no mode {}", mode));
    }
    std::string declared = *version ? version : "2.2";
    if (sta::sdc::compare_versions(declared, "1.1") < 0 || sta::sdc::compare_versions(declared, "2.2") > 0)
    {
        engine->messages().report("STA-SDC-011", sta::util::Severity::warning,
                                  std::format("sdc_version {} isn't one STA reads (1.1 to 2.2); read as 2.2", declared), file);
        declared = "2.2";
    }
    const le::StaModeData &data = *view.root().get_sta_mode(*id);
    le::StaModeChanges changes;
    changes.sdc_version = declared;
    if (*file)
    {
        std::vector<std::string> files = data.sdc_files;
        files.emplace_back(file);
        changes.sdc_files = std::move(files);
    }
    if (auto updated = view.update_sta_mode(*id, changes); !updated)
    {
        view.fail();
        return sta::tcl::error(ctx, std::format("[STA-SDC-018] {}", updated.error()));
    }
    return 0;
}

int sta_write_sdc_cmd(const char *mode, const char *file)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    std::string text;
    {
        le::ext::ReadView view = ctx.read();
        const auto id = sta::model::find_mode(view.root(), mode);
        if (!id)
            return sta::tcl::error(ctx, std::format("[STA-SDC-018] there is no mode {}", mode));
        text = sta::sdc::write_sdc(view.root(), *id, sta::sdc::tokens_of(view));
    }
    std::ofstream out(file, std::ios::binary);
    out << text;
    if (!out)
        return sta::tcl::error(ctx, std::format("[STA-SDC-055] can't write {}", file));
    sta::tcl::result(ctx, file);
    return 0;
}
