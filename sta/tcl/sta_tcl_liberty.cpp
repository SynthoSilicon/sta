// SWIG-facing C functions for Liberty libraries (plan §5.1): reading them.
// Built into the le_tcl module only.

#include "liberty/builder.hpp"
#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <string>
#include <vector>

namespace
{
    std::string describe(const sta::Error &error) { return "[" + error.id + "] " + error.text; }
}

int sta_read_liberty_cmd(const char *files)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    const auto paths = sta::util::split_tcl_list(files);
    if (!paths)
        return sta::tcl::error(ctx, "sta_read_liberty: malformed list of files");

    // Build every file first, so a bad one creates nothing.
    std::vector<sta::liberty::LibraryBuild> libraries;
    std::string errors;
    for (const std::string &path : *paths)
    {
        auto built = sta::liberty::build_file(path);
        if (!built)
        {
            errors += describe(built.error()) + "\n";
            continue;
        }
        for (const sta::Error &error : built->errors)
            errors += describe(error) + "\n";
        if (built->libraries.empty())
            errors += "[STA-LIB-012] " + path + ": has no library group\n";
        for (auto &library : built->libraries)
            libraries.push_back(std::move(library));
    }
    if (!errors.empty())
    {
        errors.pop_back();
        return sta::tcl::error(ctx, errors);
    }

    std::vector<std::string> tokens;
    {
        le::ext::WriteView view = ctx.write(std::string("sta_read_liberty ") + files);
        std::vector<le::StaLibraryId> made;
        for (auto &library : libraries)
        {
            auto id = sta::liberty::create_library(view, std::move(library));
            if (!id)
            {
                // Libraries aren't undoable: remove those this call made.
                for (le::StaLibraryId lib : made)
                    (void)view.delete_sta_library(lib);
                view.fail();
                return sta::tcl::error(ctx, describe(id.error()));
            }
            made.push_back(*id);
            tokens.push_back(view.format_token(le::ObjectId(*id)));
        }
    }
    sta::tcl::result(ctx, sta::util::join_tcl_list(tokens));
    return 0;
}

const char *sta_last_result_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    return ctx.data<sta::tcl::Buffers>().result.c_str();
}
