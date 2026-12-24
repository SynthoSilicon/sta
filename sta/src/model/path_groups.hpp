#pragma once
// The path groups STA makes itself (plan §5.8). Clocks' and group_path's groups
// are found by name too, so none of those can have one of these names.

#include <algorithm>
#include <array>
#include <string_view>

namespace sta::model
{
    /// @brief Recovery and removal checks.
    inline constexpr std::string_view auto_async = "auto_async";
    /// @brief The checks of integrated clock-gating cells.
    inline constexpr std::string_view auto_clock_gating = "auto_clock_gating";
    /// @brief Paths without a capturing clock.
    inline constexpr std::string_view auto_default = "auto_default";

    /// @brief True for a name only STA's own groups can have.
    inline bool is_auto_group(std::string_view name)
    {
        return std::ranges::contains(std::array{auto_async, auto_clock_gating, auto_default}, name);
    }
}
