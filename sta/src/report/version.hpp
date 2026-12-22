#pragma once
#include <string_view>

namespace sta::report
{
    /// @brief sta's version, as in le_extension.toml (a test compares them).
    inline constexpr std::string_view version = "0.1.0";
}
