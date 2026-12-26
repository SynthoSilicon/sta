// SWIG-facing C functions for the message commands (plan §4.5).

#include "engine/engine.hpp"
#include "results/messages.hpp"
#include "sta_tcl_common.hpp"

#include <format>
#include <string>

namespace
{
    int check_id(le::ext::ExtensionContext &ctx, const char *id)
    {
        if (sta::util::MessageLog::valid_id(id))
            return 0;
        return sta::tcl::error(ctx, std::format("'{}' is not a message id (STA-<AREA>-<nnn>, e.g. STA-SDC-012)", id));
    }
}

int sta_check_message_id_cmd(const char *id)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    return check_id(ctx, id);
}

int sta_mute_cmd(const char *id)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    if (check_id(ctx, id))
        return 1;
    sta::engine(ctx)->messages().suppress(id);
    sta::results::store_messages(ctx, sta::engine(ctx)->messages());
    return 0;
}

int sta_unmute_cmd(const char *id)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    if (check_id(ctx, id))
        return 1;
    sta::engine(ctx)->messages().unsuppress(id);
    sta::results::store_messages(ctx, sta::engine(ctx)->messages());
    return 0;
}

int sta_set_message_limit_cmd(const char *id, int limit)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    if (limit < 0)
        return sta::tcl::error(ctx, std::format("the limit must be 0 or more, not {}", limit));
    if (*id == '\0')
    {
        sta::engine(ctx)->messages().set_limit(static_cast<std::uint64_t>(limit));
        sta::results::store_messages(ctx, sta::engine(ctx)->messages());
        return 0;
    }
    if (check_id(ctx, id))
        return 1;
    sta::engine(ctx)->messages().set_limit(id, static_cast<std::uint64_t>(limit));
    sta::results::store_messages(ctx, sta::engine(ctx)->messages());
    return 0;
}

const char *sta_message_counts_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    return sta::tcl::result(ctx, sta::engine(ctx)->messages().report_text());
}

const char *sta_take_output_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    std::string text;
    if (auto engine = sta::existing_engine(ctx))
    {
        for (const std::string &line : engine->messages().take_output())
            text += line + "\n";
        sta::results::store_messages(ctx, engine->messages());
    }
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
