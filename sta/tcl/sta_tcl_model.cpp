// SWIG-facing C functions for STA's database classes (plan §3.5, §4.9):
// sta_set_option, and the command-name check the Tcl tests run over every
// registered command. Built into the le_tcl module only.

#include "model/analysis.hpp"
#include "model/command_names.hpp"
#include "sta_tcl_common.hpp"
#include "util/tcl_list.hpp"

#include <string>

int sta_set_option_cmd(const char *name, const char *value)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    sta::Result<void> result;
    {
        // One undo step, labelled as typed.
        le::ext::WriteView view = ctx.write(std::string("sta_set_option ") + name + " " + value);
        result = sta::model::set_option(view, name, value);
        if (!result)
            view.fail();
    }
    if (!result)
        return sta::tcl::error(ctx, sta::model::describe(result.error()));
    return 0;
}

const char *sta_check_command_names_cmd(const char *commands, const char *generated)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    const auto mine = sta::util::split_tcl_list(commands);
    const auto theirs = sta::util::split_tcl_list(generated);
    if (!mine || !theirs)
        return sta::tcl::result(ctx, "sta_check_command_names: malformed list");
    return sta::tcl::result(ctx, sta::util::join_tcl_list(sta::model::check_command_names(*mine, *theirs)));
}
