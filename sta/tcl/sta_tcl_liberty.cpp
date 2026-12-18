// SWIG-facing C functions for Liberty libraries (plan §5.1): reading and
// reporting them. Built into the le_tcl module only.

#include "engine/engine.hpp"
#include "liberty/report.hpp"
#include "liberty/store.hpp"
#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <format>
#include <string>
#include <vector>

namespace
{
    std::string describe(const sta::Error &error) { return "[" + error.id + "] " + error.text; }
}

int sta_read_liberty_cmd(const char *files, const char *skip)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    const auto paths = sta::util::split_tcl_list(files);
    if (!paths)
        return sta::tcl::error(ctx, "malformed list of files");
    const auto kinds = sta::util::split_tcl_list(skip);
    if (!kinds)
        return sta::tcl::error(ctx, "malformed -skip list");
    sta::liberty::BuildOptions options;
    for (const std::string &kind : *kinds)
    {
        if (kind == "ccs")
            options.skip_ccs = true;
        else if (kind == "noise")
            options.skip_noise = true;
        else if (kind == "lvf")
            options.skip_lvf = true;
        else
            return sta::tcl::error(ctx, std::format("-skip takes ccs, noise and lvf, not '{}'", kind));
    }

    // Every file is built first, in parallel, so a bad one creates nothing.
    auto engine = sta::engine(ctx);
    engine->sync_concurrency(ctx.read());
    auto builds = sta::liberty::build_files(engine->executor(), *paths, options);

    std::vector<std::string> tokens;
    {
        le::ext::WriteView view = ctx.write(std::string("sta_read_liberty ") + files);
        auto loaded = sta::liberty::load_libraries(view, std::move(builds), *paths);
        if (!loaded)
        {
            view.fail();
            std::string errors;
            for (const sta::Error &error : loaded.error())
                errors += (errors.empty() ? "" : "\n") + describe(error);
            return sta::tcl::error(ctx, errors);
        }
        sta::util::MessageLog &messages = engine->messages();
        for (const std::string &name : loaded->replaced)
            messages.report("STA-LIB-017", sta::util::Severity::warning,
                            std::format("library {} was loaded already; the one read now replaces it", name));
        const le::Root &root = view.root();
        for (le::StaLibraryId id : loaded->libraries)
        {
            tokens.push_back(view.format_token(le::ObjectId(id)));
            const le::StaLibraryData *lib = root.get_sta_library(id);
            int unsupported = 0;
            for (int n : lib->unsupported_counts)
                unsupported += n;
            if (unsupported > 0)
                messages.report("STA-LIB-018", sta::util::Severity::info,
                                std::format("library {}: {} attributes of {} kinds that STA doesn't model (sta_report_lib -unsupported {})",
                                            lib->name, unsupported, lib->unsupported_attributes.size(), tokens.back()));
        }
    }
    sta::tcl::result(ctx, sta::util::join_tcl_list(tokens));
    return 0;
}

int sta_report_lib_cmd(const char *library, const char *cells, int unsupported)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    le::ext::ReadView view = ctx.read();
    auto id = view.resolve_token<le::StaLibraryId>(library);
    if (!id || !view.root().get_sta_library(*id))
        return sta::tcl::error(ctx, std::format("'{}' isn't a loaded library (sta_library:NAME)", library));
    sta::liberty::LibraryReportOptions options;
    options.cells = cells;
    options.unsupported = unsupported != 0;
    sta::tcl::result(ctx, sta::liberty::report_library(view.root(), *id, options));
    return 0;
}

const char *sta_take_output_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    std::string text;
    if (auto engine = sta::existing_engine(ctx))
        for (const std::string &line : engine->messages().take_output())
            text += line + "\n";
    // Not in `result`, which still holds the command's own result.
    sta::tcl::Buffers &buffers = ctx.data<sta::tcl::Buffers>();
    buffers.output = std::move(text);
    return buffers.output.c_str();
}

const char *sta_last_result_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    return ctx.data<sta::tcl::Buffers>().result.c_str();
}
