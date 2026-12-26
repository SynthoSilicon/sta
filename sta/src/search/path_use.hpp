#pragma once

#include <cstdint>

namespace sta::search
{
    /// @brief What an arc is part of.
    enum class PathUse : std::uint8_t
    {
        clock, ///< a clock's network, up to the clock pin it ends at
        data,  ///< data, from the launching clock pin on
    };
}
