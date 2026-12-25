// Several neighbours' noise together (STA-123, plan §5.10.4): the highest their
// windows allow, against every placement on a grid.

#include "si/glitch.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

using namespace sta::si;

namespace
{
    // Up to `peak` in `rise`, and down in `fall`.
    Pulse triangle(double peak, double rise, double fall) { return {.times = {0, rise, rise + fall}, .volts = {0, peak, 0}, .peak = peak, .peak_time = rise}; }

    // Sources whose ramps may start between two times.
    struct Timed
    {
        std::vector<Pulse> pulses;
        std::vector<double> swings;
        std::vector<SwitchingWindow> windows;

        std::vector<GlitchSource> sources() const
        {
            std::vector<GlitchSource> out;
            for (std::size_t i = 0; i < pulses.size(); ++i)
                out.push_back({&pulses[i], swings[i]});
            return out;
        }
        std::vector<GlitchPlacement> placements() const
        {
            std::vector<GlitchPlacement> out;
            for (std::size_t i = 0; i < pulses.size(); ++i)
                for (const double at : {windows[i].first, windows[i].last})
                {
                    if (!std::isfinite(at))
                        continue;
                    GlitchPlacement p{.pivot = i};
                    for (const SwitchingWindow &w : windows)
                        p.windows.push_back({{w.first - at, w.last - at, w.period}});
                    out.push_back(std::move(p));
                }
            return out;
        }
        CombinedGlitch worst() const { return worst_glitch(sources(), placements()); }
    };
}

TEST(Glitch, AtAnyTime)
{
    // The peaks come together wherever each has its own.
    const Pulse a = triangle(0.2, 1, 1), b = triangle(0.1, 3, 3);
    const std::vector<GlitchSource> sources{{&a, 0.9}, {&b, 1.2}};
    const CombinedGlitch g = worst_glitch(sources, {});
    EXPECT_NEAR(g.height, 0.18 + 0.12, 1e-12);
    ASSERT_EQ(g.parts.size(), 2u);
    EXPECT_NEAR(g.parts[0], 0.18, 1e-12);
    EXPECT_NEAR(g.parts[1], 0.12, 1e-12);
    // 0.3 - (0.18 + 0.04) t is half at t = 0.15 / 0.22, on each side.
    EXPECT_NEAR(g.width, 2 * 0.15 / 0.22, 1e-12);
    const CombinedGlitch one = worst_glitch(std::span(sources).first(1), {});
    EXPECT_NEAR(one.height, 0.18, 1e-12);
    EXPECT_NEAR(one.width, a.width(), 1e-12);
    EXPECT_EQ(worst_glitch({}, {}).height, 0);
}

// Windows that overlap give the sum, ones far apart the higher of the two, and
// ones that nearly meet something between.
TEST(Glitch, Windows)
{
    Timed t{.pulses = {triangle(0.2, 1, 2), triangle(0.3, 1, 2)}, .swings = {1, 1}, .windows = {{0, 5}, {4, 9}}};
    EXPECT_NEAR(t.worst().height, 0.5, 1e-12);
    t.windows[1] = {20, 25};
    CombinedGlitch g = t.worst();
    EXPECT_NEAR(g.height, 0.3, 1e-12);
    EXPECT_NEAR(g.parts[0], 0, 1e-12);
    EXPECT_NEAR(g.width, t.pulses[1].width(), 1e-12);
    // The second at least 1 after the first: its peak is at half the first's fall.
    t.windows = {{0, 5}, {6, 9}};
    g = t.worst();
    EXPECT_NEAR(g.height, 0.3 + 0.1, 1e-12);
    // Again every 10: 20 is 0.
    t.windows = {{0, 5, 10}, {20, 25, 10}};
    EXPECT_NEAR(t.worst().height, 0.5, 1e-12);
    t.windows = {{0, 1, 10}, {25, 26, 10}};
    EXPECT_NEAR(t.worst().height, 0.3, 1e-12);
}

// One that switches at any time joins whichever of the others is highest, also
// when those do nothing at this receiver.
TEST(Glitch, SomeAtAnyTime)
{
    Timed t{.pulses = {triangle(0.2, 1, 2), triangle(0.3, 1, 2), triangle(0.1, 2, 2)}, .swings = {1, 1, 1}, .windows = {{0, 5}, {20, 25}, {}}};
    EXPECT_NEAR(t.worst().height, 0.4, 1e-12);
    t.pulses[0] = t.pulses[1] = Pulse{};
    EXPECT_NEAR(t.worst().height, 0.1, 1e-12);
    t.pulses[2] = Pulse{};
    EXPECT_EQ(t.worst().height, 0);
}

// Never both there: the best choice of them, not the first or the largest.
TEST(Glitch, Apart)
{
    const std::vector<Pulse> pulses{triangle(0.2, 1, 1), triangle(0.3, 1, 1), triangle(0.2, 1, 1)};
    const std::vector<GlitchSource> sources{{&pulses[0], 1}, {&pulses[1], 1}, {&pulses[2], 1}};
    EXPECT_NEAR(worst_glitch(sources, {}).height, 0.7, 1e-12);
    std::vector<std::uint8_t> apart(9, 0);
    const auto pair = [&](int i, int j) { apart[i * 3 + j] = apart[j * 3 + i] = 1; };
    pair(0, 1);
    EXPECT_NEAR(worst_glitch(sources, {}, apart).height, 0.5, 1e-12);
    pair(1, 2);
    const CombinedGlitch outer = worst_glitch(sources, {}, apart);
    EXPECT_NEAR(outer.height, 0.4, 1e-12);
    EXPECT_EQ(outer.parts[1], 0);
    pair(0, 2);
    EXPECT_NEAR(worst_glitch(sources, {}, apart).height, 0.3, 1e-12);
    // Also where windows place them.
    const Timed t{.pulses = pulses, .swings = {1, 1, 1}, .windows = {{0, 5}, {0, 5}, {0, 5}}};
    EXPECT_NEAR(worst_glitch(t.sources(), t.placements(), apart).height, 0.3, 1e-12);
}

TEST(Glitch, AsHighAsAnyPlacement)
{
    std::mt19937 random(7);
    const auto between = [&](double low, double high) { return std::uniform_real_distribution(low, high)(random); };
    for (int round = 0; round < 60; ++round)
    {
        Timed t;
        for (int i = 0; i < 3; ++i)
        {
            t.pulses.push_back(triangle(between(0.05, 0.3), between(0.3, 1), between(0.5, 2)));
            t.swings.push_back(between(0.8, 1.2));
            const double first = between(0, 5);
            t.windows.push_back({first, first + between(0, 1.5)});
        }
        constexpr int steps = 16;
        double best = 0;
        const auto start = [&](std::size_t i, int k) { return t.windows[i].first + (t.windows[i].last - t.windows[i].first) * k / steps; };
        for (int a = 0; a <= steps; ++a)
            for (int b = 0; b <= steps; ++b)
                for (int c = 0; c <= steps; ++c)
                {
                    const double starts[] = {start(0, a), start(1, b), start(2, c)};
                    for (std::size_t at = 0; at < 3; ++at) // highest at one of the peaks
                    {
                        double sum = 0;
                        for (std::size_t i = 0; i < 3; ++i)
                            sum += t.swings[i] * t.pulses[i].at(starts[at] + t.pulses[at].peak_time - starts[i]);
                        best = std::max(best, sum);
                    }
                }
        const CombinedGlitch g = t.worst();
        EXPECT_GE(g.height, best * 0.99) << round;
        // The grid misses the best by at most a step of each slope.
        EXPECT_LE(g.height, best * 1.15) << round;
        EXPECT_NEAR(g.height, g.parts[0] + g.parts[1] + g.parts[2], 1e-12);
    }
}
