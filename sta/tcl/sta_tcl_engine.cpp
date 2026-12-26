// SWIG-facing C functions for the engine (§4.9): plain C types and status
// codes, never throwing. Built into the le_tcl module only.

#include "engine/engine.hpp"
#include "results/messages.hpp"
#include "sta/sta.hpp"
#include "sta_tcl_common.hpp"

int sta_reset_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    sta::reset(ctx);
    sta::results::store_messages(ctx, sta::engine(ctx)->messages());
    return 0;
}

const char *sta_last_error_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    return ctx.data<sta::tcl::Buffers>().last_error.c_str();
}
