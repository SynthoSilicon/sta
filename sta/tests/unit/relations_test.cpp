// Setup and hold relations between clock edges (STA-062, plan §5.8.4): a table
// over clock pairs (same, divided, multiplied, shifted, falling edges, several
// pulses) and multicycles, worked out by hand; times in ns.

#include "search/relations.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace
{
    using namespace sta::search;

    struct Wave
    {
        double period;
        std::vector<double> edges;
    };
    const Wave clk10{10, {0, 5}}, clk20{20, {0, 10}}, clk5{5, {0, 2.5}}, shifted{10, {2, 7}}, quadrature{10, {2.5, 7.5}}, clk15{15, {0, 7.5}},
        clk4{4, {0, 2}}, clk6{6, {0, 3}}, third{10.0 / 3, {0, 5.0 / 3}}, late20{20, {10, 20}}, pulses{10, {0, 1, 4, 5}};
    constexpr int R = 0, F = 1;

    struct Case
    {
        std::string what;
        Wave from;
        int from_edge;
        Wave to;
        int to_edge;
        Multicycle multicycle;
        double setup, hold;
    };

    constexpr double tiny = 1e-9;

    TEST(Relations, Table)
    {
        const Multicycle one{};
        const std::vector<Case> cases{
            // One clock.
            {"same edge", clk10, R, clk10, R, one, 10, 0},
            {"half a cycle", clk10, R, clk10, F, one, 5, -5},
            {"half a cycle from the falling edge", clk10, F, clk10, R, one, 5, -5},
            {"falling to falling", clk10, F, clk10, F, one, 10, 0},
            // Divided and multiplied.
            {"to a clock divided by 2", clk10, R, clk20, R, one, 10, 0},
            {"to its falling edge", clk10, R, clk20, F, one, 10, 0},
            {"from a clock divided by 2", clk20, R, clk10, R, one, 10, 0},
            {"divided by 2, falling, to the master", clk20, F, clk10, R, one, 10, 0},
            {"divided by 2, starting half way", late20, R, clk10, R, one, 10, 0},
            {"to a clock twice as fast", clk10, R, clk5, R, one, 5, 0},
            {"from a clock twice as fast", clk5, R, clk10, R, one, 5, 0},
            {"to a clock three times as fast", clk10, R, third, R, one, 10.0 / 3, 0},
            {"from a clock three times as fast", third, R, clk10, R, one, 10.0 / 3, 0},
            {"to a fast falling edge", clk10, R, clk5, F, one, 2.5, -2.5},
            // Shifted.
            {"to a clock 2 later", clk10, R, shifted, R, one, 2, -8},
            {"from a clock 2 later", shifted, R, clk10, R, one, 8, -2},
            {"to a quarter later, falling", clk10, R, quadrature, F, one, 7.5, -2.5},
            // Periods with a longer common one: 4 and 6 meet every 12.
            {"4 to 6", clk4, R, clk6, R, one, 2, 0},
            {"6 to 4", clk6, R, clk4, R, one, 2, 0},
            {"10 to 15", clk10, R, clk15, R, one, 5, 0},
            // Two pulses a period: rising at 0 and 4, falling at 1 and 5.
            {"two pulses", pulses, R, pulses, R, one, 4, 0},
            {"two pulses, to falling", pulses, R, pulses, F, one, 1, -3},
            // Multicycles on one clock: N, then N - 1 - M cycles of hold.
            {"setup 2", clk10, R, clk10, R, {.setup = 2}, 20, 10},
            {"setup 2 -start", clk10, R, clk10, R, {.setup = 2, .setup_start = true}, 20, 10},
            {"setup 2 hold 1", clk10, R, clk10, R, {.setup = 2, .hold = 1}, 20, 0},
            {"setup 3 hold 2 -end", clk10, R, clk10, R, {.setup = 3, .hold = 2, .hold_end = true}, 30, 0},
            {"setup 3 hold 1", clk10, R, clk10, R, {.setup = 3, .hold = 1}, 30, 10},
            {"hold 1 alone", clk10, R, clk10, R, {.hold = 1}, 10, -10},
            {"setup 0", clk10, R, clk10, R, {.setup = 0}, 0, -10},
            {"setup 2 hold 1, half cycle", clk10, R, clk10, F, {.setup = 2, .hold = 1}, 15, -5},
            // From a slow to a fast clock: -end counts fast cycles, -start slow ones.
            {"slow to fast, setup 2", clk20, R, clk10, R, {.setup = 2}, 20, 10},
            {"slow to fast, setup 2 hold 1 -end", clk20, R, clk10, R, {.setup = 2, .hold = 1, .hold_end = true}, 20, 0},
            {"slow to fast, setup 2 hold 1 -start", clk20, R, clk10, R, {.setup = 2, .hold = 1}, 20, -10},
            {"slow to fast, setup 2 -start", clk20, R, clk10, R, {.setup = 2, .setup_start = true}, 30, 20},
            // From a fast to a slow clock.
            {"fast to slow, setup 2", clk10, R, clk20, R, {.setup = 2}, 30, 20},
            {"fast to slow, setup 2 -start", clk10, R, clk20, R, {.setup = 2, .setup_start = true}, 20, 10},
            {"fast to slow, setup 2 -start hold 1", clk10, R, clk20, R, {.setup = 2, .setup_start = true, .hold = 1}, 20, 0},
            {"fast to slow, setup 2 -start hold 1 -end", clk10, R, clk20, R, {.setup = 2, .setup_start = true, .hold = 1, .hold_end = true}, 20, -10},
            // A shifted clock's usual fix: the edge after.
            {"to 2 later, setup 2", clk10, R, shifted, R, {.setup = 2}, 12, 2},
            {"to 2 later, setup 2 hold 1", clk10, R, shifted, R, {.setup = 2, .hold = 1}, 12, -8},
        };
        for (const Case &c : cases)
        {
            const Relation r = relate({c.from.edges, c.from_edge, c.from.period}, {c.to.edges, c.to_edge, c.to.period}, c.multicycle, 1000);
            EXPECT_TRUE(r.expanded) << c.what;
            EXPECT_NEAR(r.setup, c.setup, tiny) << c.what;
            EXPECT_NEAR(r.hold, c.hold, tiny) << c.what;
        }
    }

    TEST(Relations, WhereTheWorstEdgesAre)
    {
        // 4 to 6: launched at 4, caught at 6; the edges at 0 are the hold's.
        const Relation r = relate({clk4.edges, R, 4}, {clk6.edges, R, 6}, {}, 1000);
        EXPECT_NEAR(r.setup_launch, 4, tiny);
        EXPECT_NEAR(r.hold_launch, 0, tiny);
    }

    TEST(Relations, TooManyEdges)
    {
        // 10 and 3.337 meet after 33370: only the launch at 0 is looked at.
        const std::vector<double> odd{0, 1};
        const Relation r = relate({clk10.edges, R, 10}, {odd, R, 3.337}, {}, 1000);
        EXPECT_FALSE(r.expanded);
        EXPECT_NEAR(r.setup, 3.337, tiny);
        EXPECT_NEAR(r.hold, 0, tiny);
        // The limit counts both clocks' edges in the common period: 2 + 3 here.
        EXPECT_FALSE(relate({clk6.edges, R, 6}, {clk4.edges, R, 4}, {}, 4).expanded);
        EXPECT_TRUE(relate({clk6.edges, R, 6}, {clk4.edges, R, 4}, {}, 5).expanded);
    }

    TEST(Relations, RoundedPeriods)
    {
        // A third typed with 10 digits, and one that drifts by rounding over
        // 300 periods: still the same edges, at any scale.
        const std::vector<double> typed{0, 1.666666667e-9}, exact{0, 5e-9};
        const Relation r = relate({typed, R, 3.333333333e-9}, {exact, R, 10e-9}, {}, 1000);
        EXPECT_TRUE(r.expanded);
        EXPECT_NEAR(r.setup, 3.333333333e-9, 1e-17);
        EXPECT_NEAR(r.hold, 0, 1e-17);
        const std::vector<double> fast{0, 0.05e-9};
        const Relation many = relate({fast, R, 0.1e-9}, {exact, R, 30e-9}, {}, 1000);
        EXPECT_TRUE(many.expanded);
        EXPECT_NEAR(many.setup, 0.1e-9, 1e-17);
        EXPECT_NEAR(many.hold, 0, 1e-17);
    }

    TEST(Relations, Latches)
    {
        const auto near = [](const LatchRelation &r, double opening, double setup, double hold, double open_for)
        {
            EXPECT_NEAR(r.opening, opening, tiny);
            EXPECT_NEAR(r.closing.setup, setup, tiny);
            EXPECT_NEAR(r.closing.hold, hold, tiny);
            EXPECT_NEAR(r.open_for, open_for, tiny);
        };
        const EdgeTrain rise{clk10.edges, R, 10}, fall{clk10.edges, F, 10};
        // Open while the clock is high: launched as it opens, data belongs to the next opening.
        near(relate_latch(rise, rise, fall, 1000), 10, 15, 5, 5);
        near(relate_latch(fall, rise, fall, 1000), 5, 10, 0, 5);
        // Open while it is low.
        near(relate_latch(rise, fall, rise, 1000), 5, 10, 0, 5);
        near(relate_latch(fall, fall, rise, 1000), 10, 15, 5, 5);
        // A short pulse.
        const std::vector<double> pulse{0, 1};
        near(relate_latch({pulse, R, 10}, {pulse, R, 10}, {pulse, F, 10}, 1000), 10, 11, 1, 1);
        // Launched while it is open: the next opening too.
        const std::vector<double> later{2, 7};
        near(relate_latch({later, R, 10}, rise, fall, 1000), 8, 13, 3, 5);
        // From a clock twice as fast: launched at 5 for the setup; at 0, it mustn't get
        // in before the latch closes at 5.
        const std::vector<double> fast{0, 2.5};
        near(relate_latch({fast, R, 5}, rise, fall, 1000), 5, 10, 5, 5);
        // Two pulses of unlike width: the nearest opening, the longest stay open.
        const std::vector<double> two{0, 1, 4, 7};
        near(relate_latch(rise, {two, R, 10}, {two, F, 10}, 1000), 4, 7, 1, 3);
        // One edge that makes both (a pulse generator).
        near(relate_latch(rise, rise, rise, 1000), 10, 10, 0, 0);
    }
}
