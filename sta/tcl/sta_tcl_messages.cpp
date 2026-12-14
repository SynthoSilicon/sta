// SWIG-facing C functions for the message commands (plan §4.5).

#include "engine/engine.hpp"
#include "sta_tcl_common.hpp"

#include <format>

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

int sta_suppress_message_cmd(const char *id)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    if (check_id(ctx, id))
        return 1;
    sta::engine(ctx)->messages().suppress(id);
    return 0;
}

int sta_unsuppress_message_cmd(const char *id)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    if (check_id(ctx, id))
        return 1;
    sta::engine(ctx)->messages().unsuppress(id);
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
        return 0;
    }
    if (check_id(ctx, id))
        return 1;
    sta::engine(ctx)->messages().set_limit(id, static_cast<std::uint64_t>(limit));
    return 0;
}

const char *sta_report_messages_cmd()
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    return sta::tcl::result(ctx, sta::engine(ctx)->messages().report_text());
}
