#pragma once
// Table interpolation as Liberty tables need it (plan §5.7.2): linear in each
// index, extrapolating linearly past the ends; a one-point index is constant.

#include <cassert>
#include <cstddef>
#include <span>

namespace sta::util
{
    /// @brief Where `x` falls on an index: value = v[lo] * (1 - t) + v[lo + 1] * t.
    /// `t` is outside [0, 1] when extrapolating. A one-point index gives lo 0, t 0.
    struct Bracket
    {
        std::size_t lo = 0;
        double t = 0;
    };

    /// @brief Brackets `x` on a strictly increasing index.
    template <class T>
    Bracket bracket(std::span<const T> index, double x)
    {
        const std::size_t n = index.size();
        assert(n >= 1);
        if (n == 1)
            return {0, 0.0};
        // Binary search for the last lo with index[lo] <= x, clamped to [0, n-2].
        std::size_t lo = 0, hi = n - 1;
        while (hi - lo > 1)
        {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (static_cast<double>(index[mid]) <= x)
                lo = mid;
            else
                hi = mid;
        }
        const double x0 = index[lo], x1 = index[lo + 1];
        return {lo, (x - x0) / (x1 - x0)};
    }

    namespace detail
    {
        inline double lerp(double a, double b, double t) { return a + (b - a) * t; }
        inline double at(const Bracket &b, std::size_t n, std::size_t step, auto value)
        {
            return n == 1 ? value(0) : lerp(value(b.lo * step), value((b.lo + 1) * step), b.t);
        }
    }

    /// @brief values[i] at index1[i].
    template <class T, class V>
    double interpolate(std::span<const T> index1, std::span<const V> values, double x1)
    {
        assert(values.size() == index1.size());
        const Bracket b = bracket(index1, x1);
        return detail::at(b, index1.size(), 1, [&](std::size_t i) { return static_cast<double>(values[i]); });
    }

    /// @brief values[i * index2.size() + j] at (index1[i], index2[j]).
    template <class T, class V>
    double interpolate(std::span<const T> index1, std::span<const T> index2, std::span<const V> values, double x1, double x2)
    {
        assert(values.size() == index1.size() * index2.size());
        const Bracket b1 = bracket(index1, x1), b2 = bracket(index2, x2);
        const std::size_t n2 = index2.size();
        return detail::at(b1, index1.size(), n2,
                          [&](std::size_t row)
                          { return detail::at(b2, n2, 1, [&](std::size_t j) { return static_cast<double>(values[row + j]); }); });
    }

    /// @brief values[(i * index2.size() + j) * index3.size() + k] at (index1[i], index2[j], index3[k]).
    template <class T, class V>
    double interpolate(std::span<const T> index1, std::span<const T> index2, std::span<const T> index3, std::span<const V> values,
                       double x1, double x2, double x3)
    {
        assert(values.size() == index1.size() * index2.size() * index3.size());
        const Bracket b1 = bracket(index1, x1), b2 = bracket(index2, x2), b3 = bracket(index3, x3);
        const std::size_t n2 = index2.size(), n3 = index3.size();
        return detail::at(b1, index1.size(), n2 * n3,
                          [&](std::size_t plane)
                          {
                              return detail::at(b2, n2, n3,
                                                [&](std::size_t row) {
                                                    return detail::at(b3, n3, 1,
                                                                      [&](std::size_t k) { return static_cast<double>(values[plane + row + k]); });
                                                });
                          });
    }
}
