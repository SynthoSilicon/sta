#pragma once
// sta's core: what its Tcl commands do, callable from C++ and tests.

#include <le/extension.hpp>

namespace sta
{
    /// @brief How many placements the current layout has (0 with no layout open).
    int placement_count(le::ext::ExtensionContext &ctx);
}
