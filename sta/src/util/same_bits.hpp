#pragma once
// Exact comparison of worked-out numbers. An incremental update stops where
// nothing changed, and is equal to a full run only if "nothing" means no bit.

#include <bit>
#include <cstdint>
#include <span>

namespace sta::util
{
    inline bool same_bits(double a, double b) { return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b); }

    template <typename T, std::size_t N>
    bool same_bits(const T (&a)[N], const T (&b)[N])
    {
        for (std::size_t i = 0; i < N; ++i)
            if (!same_bits(a[i], b[i]))
                return false;
        return true;
    }
}
