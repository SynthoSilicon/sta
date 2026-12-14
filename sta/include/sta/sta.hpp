#pragma once
// sta's public C++ API for other extensions (§5.14 of plans/PLAN.md).
// Only headers under include/sta/ are API; everything under src/ is private.

#include <le/extension.hpp>

namespace sta
{
    /// @brief Discards the session's timing engine and starts an empty one
    /// (`sta_reset`). Database objects are untouched.
    void reset(le::ext::ExtensionContext &ctx);
}
