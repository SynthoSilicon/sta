#pragma once
// How far times vary around their means, for statistical timing: the variance and
// the third central moment, both of which add up along a path, and how much worse than its
// mean a time is taken for them.
//
// The third moment is counted against the slack: positive where the time's longer
// tail is towards less slack, which is late for late times and checks and early for early times.
// So those of the times in a slack add up as their variances do.
//
// margin() grows with either, for whatever the other: where ways meet, the largest of each
// make a bound of them all. For that the skewness third / variance^1.5 only counts up to
// skew_limit(), and from one standard deviation on. Sums stay within that limit when
// their parts do. Taking a part out again, such as what two clocks share, never makes it
// larger either, whichever way that part leans.

#include "util/same_bits.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace sta::search
{
    struct Spread
    {
        double variance = 0;
        double third = 0;

        Spread &operator+=(const Spread &o)
        {
            variance += o.variance;
            third += o.third;
            return *this;
        }
        friend Spread operator+(Spread a, const Spread &b) { return a += b; }
        friend Spread operator-(const Spread &a, const Spread &b) { return {a.variance - b.variance, a.third - b.third}; }
        bool operator==(const Spread &) const = default;
    };
    /// @brief [early/late][transition].
    using Spreads = std::array<std::array<Spread, 2>, 2>;

    inline bool same_bits(const Spread &a, const Spread &b) { return util::same_bits(a.variance, b.variance) && util::same_bits(a.third, b.third); }

    /// @brief The largest of each: no way with one of the two is worse, whatever comes after.
    inline Spread worst(const Spread &a, const Spread &b) { return {std::max(a.variance, b.variance), std::max(a.third, b.third)}; }

    /// @brief What the skewness is multiplied by at this many standard deviations
    /// (the second term of the Cornish-Fisher expansion).
    inline double skew_weight(double sigmas) { return sigmas > 1 ? (sigmas * sigmas - 1) / 6 : 0; }
    /// @brief The largest skewness that counts, either way.
    inline double skew_limit(double sigmas)
    {
        // With n deviations and a limit L, margin() grows with the variance while (n² - 1) L <= 3n. A part with v of the rest's
        // variance and a skewness of -L adds to it for every v while (n² - 1) L / 6 (v + v^1.5) <= n (1 + v) (sqrt(1 + v) - 1), where
        // the right side's factor of n is never below 0.392 (v + v^1.5): the tighter of the two.
        return sigmas > 1 ? std::min(1.0, 2.35 * sigmas / (sigmas * sigmas - 1)) : 1;
    }

    /// @brief With no more skewness than counts.
    inline Spread limited(const Spread &s, double sigmas)
    {
        if (s.third == 0)
            return s;
        const double variance = std::max(0.0, s.variance), most = skew_limit(sigmas) * variance * std::sqrt(variance);
        return {s.variance, std::clamp(s.third, -most, most)};
    }

    /// @brief How much worse than its mean a time is at so many standard deviations.
    inline double margin(double sigmas, const Spread &s)
    {
        if (sigmas == 0)
            return 0;
        const double variance = std::max(0.0, s.variance), even = sigmas * std::sqrt(variance);
        return s.third == 0 || variance == 0 ? even : even + skew_weight(sigmas) * limited(s, sigmas).third / variance;
    }
}
