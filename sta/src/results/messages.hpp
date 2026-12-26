#pragma once
// The messages so far as objects (StaMessage), one for each id.

#include "util/messages.hpp"

#include <le/extension.hpp>

namespace sta::results
{
    /// @brief Makes the session's StaMessage objects what `log` holds: made, updated and
    /// deleted as needed. Writes nothing when they are already. Takes the session's
    /// lock itself: call it without a view.
    void store_messages(le::ext::ExtensionContext &ctx, const util::MessageLog &log);
}
