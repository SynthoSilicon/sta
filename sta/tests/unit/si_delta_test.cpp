// What crosstalk adds to a net's delay and slew (STA-122, plan §5.10.3):
// against closed forms, and against trying every alignment.

#include "si/delta.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace
{
    using namespace sta::si;
    using sta::delaycalc::LoadFractions;
    using sta::delaycalc::WireModel;

    constexpr double ff = 1e-15, ps = 1e-12;
    constexpr LoadFractions middle{0.5, 0.2, 0.8};

    // The noise on a net of 1 kohm and 10 fF, `coupling` of them to the aggressor.
    Pulse pulse(double coupling, double ramp, double ohms = 1000)
    {
        const std::vector<double> caps{10 * ff};
        const auto solver = VictimSolver::of({.node_count = 1, .resistors = {}, .caps = caps, .driver = 0, .driver_ohms = ohms});
        const std::vector<Injection> at{{0, coupling}};
        const std::vector<std::uint32_t> receiver{0};
        return solver->noise(at, ramp, receiver)->front();
    }

    const std::vector<SwitchingWindow> always{{}};

    double crossing(const VictimTransition &v, double fraction) { return v.wire.crossing(fraction, v.ramp); }

    // The last (or first) crossing of the threshold, sampled. A pulse whose peak comes
    // outside the victim's transition counts only during that.
    double sampled(const VictimTransition &v, std::span<const SwitchingAggressor> aggressors, std::span<const double> starts, bool late, double fraction)
    {
        const double dt = 0.05 * ps;
        const double from = crossing(v, settled_fraction), to = crossing(v, 1 - settled_fraction);
        double found = -1;
        for (double t = -100 * ps; t < 300 * ps; t += dt)
        {
            double w = v.wire.response(t, v.ramp);
            for (std::size_t i = 0; i < aggressors.size(); ++i)
                if (const double peak = starts[i] + aggressors[i].pulse->peak_time; (t >= from && t <= to) || (peak >= from && peak <= to))
                    w += (late ? -1 : 1) * aggressors[i].swing * aggressors[i].pulse->at(t - starts[i]);
            if (late ? w < fraction : w >= fraction)
            {
                found = t;
                if (!late)
                    break;
            }
        }
        return found;
    }
}

// Aggressors free to switch at any time put their peaks together where the
// victim is that far past its threshold.
TEST(CrosstalkDelta, FreeAggressors)
{
    const Pulse a = pulse(2 * ff, 20 * ps), b = pulse(1 * ff, 30 * ps);
    const SwitchingAggressor both[] = {{&a, 1, always}, {&b, 1.2, always}};
    for (double tau : {0.0, 15 * ps})
    {
        const VictimTransition v{WireModel::elmore(tau), 40 * ps, middle};
        const double noise = a.peak + 1.2 * b.peak;
        const Delta late = crosstalk_delta(v, both, true), early = crosstalk_delta(v, both, false);
        EXPECT_NEAR(late.delay, crossing(v, 0.5 + noise) - crossing(v, 0.5), 1e-3 * ps);
        EXPECT_NEAR(early.delay, crossing(v, 0.5 - noise) - crossing(v, 0.5), 1e-3 * ps);
        EXPECT_GT(late.delay, 0);
        EXPECT_LT(early.delay, 0);
        EXPECT_GE(late.slew, 0);
        EXPECT_LE(early.slew, 0);
        ASSERT_EQ(late.starts.size(), 2u);
        EXPECT_NEAR(late.starts[0] + a.peak_time, crossing(v, 0.5 + noise), 1e-3 * ps);
        EXPECT_NEAR(late.starts[1] + b.peak_time, crossing(v, 0.5 + noise), 1e-3 * ps);
    }
}

// Nothing couples, nothing switches in time, or only much too early or late.
TEST(CrosstalkDelta, NoEffect)
{
    const Pulse a = pulse(2 * ff, 20 * ps), none;
    const VictimTransition v{WireModel::elmore(10 * ps), 40 * ps, middle};
    const std::vector<SwitchingWindow> early{{-900 * ps, -600 * ps}}, late{{900 * ps, 1200 * ps}};
    for (bool l : {false, true})
    {
        for (const SwitchingAggressor &x : {SwitchingAggressor{&a, 1, {}}, SwitchingAggressor{&none, 1, always}, SwitchingAggressor{&a, 0, always},
                                            SwitchingAggressor{&a, 1, early}, SwitchingAggressor{&a, 1, late}})
        {
            const Delta d = crosstalk_delta(v, std::span(&x, 1), l);
            EXPECT_EQ(d.delay, 0);
            EXPECT_EQ(d.slew, 0);
            EXPECT_TRUE(std::isnan(d.starts[0]));
        }
        EXPECT_EQ(crosstalk_delta(v, {}, l).delay, 0);
    }
    // The same windows again every 100 ps do reach it.
    const std::vector<SwitchingWindow> again{{-900 * ps, -830 * ps, 100 * ps}};
    const SwitchingAggressor x{&a, 1, again};
    EXPECT_GT(crosstalk_delta(v, std::span(&x, 1), true).delay, 0);
}

// The wider the window the larger the change, up to that of a free one.
TEST(CrosstalkDelta, HonoursWindows)
{
    const Pulse a = pulse(3 * ff, 20 * ps);
    const VictimTransition v{WireModel::elmore(10 * ps), 40 * ps, middle};
    const SwitchingAggressor free{&a, 1, always};
    for (bool late : {true, false})
    {
        const double most = std::abs(crosstalk_delta(v, std::span(&free, 1), late).delay);
        double last = 0;
        for (double w = -60; w <= 60; w += 5)
        {
            // Late: the aggressor may start up to w; early: from -w on.
            const std::vector<SwitchingWindow> window{late ? SwitchingWindow{-200 * ps, w * ps} : SwitchingWindow{-w * ps, 200 * ps}};
            const SwitchingAggressor x{&a, 1, window};
            const double d = std::abs(crosstalk_delta(v, std::span(&x, 1), late).delay);
            EXPECT_GE(d, last - 1e-6 * ps) << w;
            last = d;
        }
        EXPECT_NEAR(last, most, 1e-6 * ps);
        EXPECT_GT(most, 5 * ps);
    }
}

// Random victims, aggressors and windows, against trying every pair of starts.
TEST(CrosstalkDelta, MatchesTryingEveryAlignment)
{
    std::mt19937 random(122);
    const auto uniform = [&](double low, double high) { return std::uniform_real_distribution<>(low, high)(random); };
    int moved = 0;
    for (int i = 0; i < 40; ++i)
    {
        SCOPED_TRACE(i);
        const Pulse a = pulse(uniform(0.5, 3) * ff, uniform(10, 60) * ps), b = pulse(uniform(0.5, 2) * ff, uniform(10, 60) * ps, 500);
        const VictimTransition v{WireModel::elmore(uniform(0, 1) < 0.3 ? 0 : uniform(2, 30) * ps), uniform(10, 80) * ps, middle};
        const double a_first = uniform(-60, 60) * ps, b_first = uniform(-60, 60) * ps;
        const std::vector<SwitchingWindow> wa{{a_first, a_first + uniform(0, 40) * ps}}, wb{{b_first, b_first + uniform(0, 40) * ps}};
        const SwitchingAggressor both[] = {{&a, 1, wa}, {&b, 1, wb}};
        for (bool late : {true, false})
        {
            SCOPED_TRACE(late);
            const Delta d = crosstalk_delta(v, both, late);
            const double quiet = crossing(v, 0.5);
            double worst = quiet;
            constexpr int tries = 6;
            for (int x = 0; x <= tries; ++x)
                for (int y = 0; y <= tries; ++y)
                {
                    double starts[] = {wa[0].first + (wa[0].last - wa[0].first) * x / tries, wb[0].first + (wb[0].last - wb[0].first) * y / tries};
                    const double t = sampled(v, both, starts, late, 0.5);
                    worst = late ? std::max(worst, t) : std::min(worst, t);
                }
            // Never less than any alignment gives, and what the chosen one does.
            const double tolerance = 0.1 * ps;
            EXPECT_GE((late ? 1 : -1) * (quiet + d.delay - worst), -tolerance);
            double chosen[] = {d.starts[0], d.starts[1]};
            for (double &s : chosen)
                if (std::isnan(s))
                    s = 1; // a second later
            EXPECT_NEAR(sampled(v, both, chosen, late, 0.5), quiet + d.delay, tolerance);
            const double slew = (sampled(v, both, chosen, late, 0.8) - sampled(v, both, chosen, late, 0.2)) / 0.6;
            const double before = (crossing(v, 0.8) - crossing(v, 0.2)) / 0.6;
            EXPECT_NEAR(d.slew, late ? std::max(0.0, slew - before) : std::min(0.0, slew - before), 0.3 * ps);
            moved += d.delay != 0;
        }
    }
    EXPECT_GT(moved, 50);
}

// Two nets that switch at the very same time disturb each other, although the noise is
// highest only when the victim is nearly done.
TEST(CrosstalkDelta, SwitchingTogether)
{
    const Pulse a = pulse(4 * ff, 40 * ps);
    const VictimTransition v{WireModel::elmore(0), 40 * ps, middle};
    ASSERT_GT(a.peak_time, crossing(v, 1 - settled_fraction));
    const std::vector<SwitchingWindow> now{{0, 0}};
    const SwitchingAggressor x{&a, 1, now};
    const Delta late = crosstalk_delta(v, std::span(&x, 1), true), early = crosstalk_delta(v, std::span(&x, 1), false);
    // The noise at the crossing itself puts it off.
    const double t = crossing(v, 0.5) + late.delay, u = crossing(v, 0.5) + early.delay;
    EXPECT_GT(late.delay, 1 * ps);
    EXPECT_LT(early.delay, -1 * ps);
    EXPECT_NEAR(v.wire.response(t, v.ramp) - a.at(t), 0.5, 1e-6);
    EXPECT_NEAR(v.wire.response(u, v.ramp) + a.at(u), 0.5, 1e-6);
    EXPECT_EQ(late.starts[0], 0);
}

// Noise large enough to undo the whole transition still gives a finite
// change: a settled net's noise is a glitch, not a delay.
TEST(CrosstalkDelta, HugeNoiseIsBounded)
{
    const Pulse a = pulse(9 * ff, 5 * ps);
    ASSERT_GT(a.peak, 0.5);
    const VictimTransition v{WireModel::elmore(10 * ps), 40 * ps, middle};
    const SwitchingAggressor x{&a, 1.5, always};
    const Delta late = crosstalk_delta(v, std::span(&x, 1), true), early = crosstalk_delta(v, std::span(&x, 1), false);
    EXPECT_GT(late.delay, crossing(v, 1 - settled_fraction) - crossing(v, 0.5));
    EXPECT_LT(late.delay, crossing(v, 1 - settled_fraction) - crossing(v, 0.5) + a.times.back());
    EXPECT_LT(early.delay, 0);
    EXPECT_GT(early.delay, -crossing(v, 0.5) - a.times.back());
    EXPECT_LE(early.slew, 0);
    // A step into a net without wire resistance.
    const VictimTransition step{{}, 0, middle};
    EXPECT_TRUE(std::isfinite(crosstalk_delta(step, std::span(&x, 1), true).delay));
    EXPECT_TRUE(std::isfinite(crosstalk_delta(step, std::span(&x, 1), false).delay));
}
