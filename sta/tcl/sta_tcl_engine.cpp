// SWIG-facing C functions for the engine (§4.9): plain C types and status
// codes, never throwing. Built into the le_tcl module only.

#include "sta/sta.hpp"

#include <le/extension_tcl.hpp>

int sta_reset_cmd()
{
    le::ext::ExtensionContext ctx(le::ext::tcl_session(), "sta");
    sta::reset(ctx);
    return 0;
}
