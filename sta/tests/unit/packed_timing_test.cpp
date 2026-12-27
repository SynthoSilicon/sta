#include "delaycalc/edge_timing.hpp"
#include "delaycalc/packed_timing.hpp"
#include "util/same_bits.hpp"

#include <gtest/gtest.h>

#include <random>

namespace
{
    using namespace sta::delaycalc;

    // The cases whose bit (4 * mm + 2 * in + out) is set.
    EdgeTiming with(unsigned cases, unsigned seed = 1)
    {
        std::mt19937 random(seed);
        std::uniform_real_distribution<double> some(-1e-9, 1e-9);
        EdgeTiming t = no_timing();
        for (int i = 0; i < 8; ++i)
            if (cases >> i & 1)
            {
                t.delay[i >> 2][i >> 1 & 1][i & 1] = some(random);
                t.slew[i >> 2][i >> 1 & 1][i & 1] = some(random);
            }
        return t;
    }
    bool equal(const EdgeTiming &a, const EdgeTiming &b)
    {
        return sta::util::same_bits(a.delay, b.delay) && sta::util::same_bits(a.slew, b.slew) && a.beyond == b.beyond && a.unsettled == b.unsettled;
    }
}

// Whatever transitions an edge has, all of it comes back, from a copy too.
TEST(PackedTiming, EverySetOfCases)
{
    for (unsigned cases = 0; cases < 256; ++cases)
    {
        EdgeTiming t = with(cases);
        t.beyond = 0.5;
        t.unsettled = cases % 2;
        const PackedTiming packed(t);
        EXPECT_TRUE(equal(packed.unpacked(), t)) << cases;
        for (int i = 0; i < 8; ++i)
        {
            const int mm = i >> 2, in = i >> 1 & 1, out = i & 1;
            EXPECT_TRUE(sta::util::same_bits(packed.delay(mm, in, out), t.delay[mm][in][out])) << cases;
            EXPECT_TRUE(sta::util::same_bits(packed.slew(mm, in, out), t.slew[mm][in][out])) << cases;
        }
        PackedTiming copy(packed);
        EXPECT_TRUE(copy.same(packed)) << cases;
        copy = PackedTiming(with(0));
        EXPECT_EQ(copy.same(packed), false) << cases;
        copy = packed;
        EXPECT_TRUE(equal(copy.unpacked(), t)) << cases;
        // Another set of cases, and the same one with other values.
        for (unsigned other = 0; other < 256; ++other)
            EXPECT_EQ(PackedTiming(with(other)).same(PackedTiming(with(cases))), other == cases) << other << " " << cases;
        EXPECT_EQ(PackedTiming(with(cases, 2)).same(PackedTiming(with(cases))), cases == 0) << cases;
    }
    EXPECT_TRUE(PackedTiming().same(PackedTiming(no_timing())));
}

// What isn't a delay or a transition counts too, whole or not.
TEST(PackedTiming, ComparesTheRest)
{
    for (const unsigned cases : {0b10011001u, 0b11111111u})
    {
        EdgeTiming t = with(cases);
        const PackedTiming before(t);
        t.beyond = 0.25;
        EXPECT_FALSE(PackedTiming(t).same(before));
        t.beyond = 0;
        t.unsettled = true;
        EXPECT_FALSE(PackedTiming(t).same(before));
        t.unsettled = false;
        t.slew[1][1][1] *= 2;
        EXPECT_FALSE(PackedTiming(t).same(before));
    }
    EXPECT_LE(sizeof(PackedTiming), 80u);
}
