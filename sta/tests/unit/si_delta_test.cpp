// What crosstalk adds to a net's delay and slew (STA-122, plan §5.10.3):
// against closed forms, against the same net followed in very small steps, and against trying
// every alignment.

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
    constexpr double farads = 10 * ff, tau = 1000 * farads;

    // The noise on a net of 10 fF that 1 kohm holds, `coupling` of them to the aggressor.
    Pulse pulse(double coupling, double ramp, double ohms = 1000)
    {
        const std::vector<double> caps{farads};
        const auto solver = VictimSolver::of({.node_count = 1, .resistors = {}, .caps = caps, .driver = 0, .driver_ohms = ohms});
        const std::vector<Injection> at{{0, coupling}};
        const std::vector<std::uint32_t> receiver{0};
        return solver->noise(at, ramp, receiver)->front();
    }

    // An aggressor with that noise.
    struct Neighbour
    {
        double coupling, ramp;
        Pulse noise = pulse(coupling, ramp);
        SwitchingAggressor with(std::span<const SwitchingWindow> windows, double swing = 1) const
        {
            return {.pulse = &noise, .ramp = ramp, .share = coupling / farads, .swing = swing, .windows = windows};
        }
    };

    VictimTransition victim(double ramp, double wire = 0)
    {
        return {.wire = WireModel::elmore(wire), .ramp = ramp, .tau = tau, .driver = SaturatingDriver::of(ramp, 0.2, 0.8), .at = middle};
    }

    const std::vector<SwitchingWindow> always{{}};

    double crossing(const VictimTransition &v, double fraction) { return v.wire.crossing(fraction, v.ramp); }

    // The last (or first) crossing of `fraction`, with the net's charge followed in small steps.
    double sampled(const VictimTransition &v, std::span<const SwitchingAggressor> aggressors, std::span<const double> starts, bool late, double fraction)
    {
        const double dt = v.ramp / 4000;
        double found = -1, u = 0, quiet = 0;
        for (double t = -5 * v.ramp; t < 12 * v.ramp; t += dt)
        {
            if (const bool below = v.wire.response(t, v.ramp) + u - quiet < fraction; below == late)
            {
                found = t;
                if (!late)
                    break;
            }
            const auto current = [&](double level)
            {
                const double left = (t < 0 ? 0 : 1) - level, x = std::min(std::abs(left) / 0.5, 1.0);
                return std::copysign(v.driver.rate() * x * (2 - x), left);
            };
            double noise = 0;
            for (std::size_t i = 0; i < aggressors.size(); ++i)
                if (t >= starts[i] && t < starts[i] + aggressors[i].ramp)
                    noise += aggressors[i].share * aggressors[i].swing / aggressors[i].ramp;
            u += dt * (current(u) + (late ? -noise : noise));
            quiet += dt * current(quiet);
        }
        return found;
    }
}

// The driver takes a net from threshold to threshold in the time it was made for, and what it
// gives falls to nothing at the rail.
TEST(SaturatingDriver, FollowsTheTransition)
{
    for (const auto &[lower, upper] : {std::pair(0.2, 0.8), std::pair(0.1, 0.9), std::pair(0.3, 0.7), std::pair(0.6, 0.95), std::pair(0.1, 0.4)})
    {
        const SaturatingDriver d = SaturatingDriver::of(40 * ps, lower, upper);
        double t = 0, from = -1, to = -1;
        for (double u = 0; to < 0; t += 0.002 * ps)
        {
            if (from < 0 && u >= lower)
                from = t;
            if (u >= upper)
                to = t;
            u += 0.002 * ps * d.speed(1 - u);
        }
        EXPECT_NEAR((to - from) / (upper - lower), 40 * ps, 0.05 * ps) << lower << " " << upper;
    }
    const SaturatingDriver d = SaturatingDriver::of(40 * ps, 0.2, 0.8);
    EXPECT_EQ(d.speed(1), d.rate());
    EXPECT_EQ(d.speed(0.5), d.rate());
    EXPECT_EQ(d.speed(1.7), d.rate());
    EXPECT_NEAR(d.speed(0.25), 0.75 * d.rate(), 1);
    EXPECT_EQ(d.speed(0), 0);
    EXPECT_EQ(d.speed(-0.25), -d.speed(0.25));
    // As far from the rail as noise keeps the net, the driver gives as much as the noise takes.
    for (const double part : {0.0, 0.1, 0.5, 0.99})
        EXPECT_NEAR(d.speed(d.offset(part * d.rate())), part * d.rate(), 1e-9 * d.rate());
    EXPECT_TRUE(std::isinf(SaturatingDriver::of(0, 0.2, 0.8).rate()));
}

// While the driver saturates, noise is as much charge that it has to replace, whenever it
// came: nothing of it is gone at the threshold.
TEST(CrosstalkDelta, ChargeStays)
{
    const Neighbour a{1.5 * ff, 5 * ps};
    for (const double wire : {0.0, 10 * ps})
    {
        const VictimTransition v = victim(80 * ps, wire);
        double least = 1, most = 0;
        for (const double start : {2 * ps, 10 * ps, 18 * ps})
        {
            const std::vector<SwitchingWindow> window{{start, start}};
            const SwitchingAggressor x = a.with(window);
            const Delta early = crosstalk_delta(v, std::span(&x, 1), false);
            EXPECT_NEAR(early.delay, crossing(v, 0.5 - 0.15) - crossing(v, 0.5), 0.6 * ps);
            EXPECT_EQ(early.starts[0], start);
            const double late = crosstalk_delta(v, std::span(&x, 1), true).delay;
            // Past the threshold the driver gives less, but more to the net that lags.
            EXPECT_GT(late, 0.8 * 0.15 * 80 * ps);
            EXPECT_LT(late, 1.1 * 0.15 * 80 * ps);
            least = std::min(least, late);
            most = std::max(most, late);
        }
        EXPECT_NEAR(least, most, 0.05 * ps);
    }
}

// Aggressors free to switch at any time do as much as together, and more than any alone.
TEST(CrosstalkDelta, FreeAggressors)
{
    const Neighbour a{2 * ff, 20 * ps}, b{1 * ff, 30 * ps};
    const SwitchingAggressor both[] = {a.with(always), b.with(always, 1.2)};
    for (double wire : {0.0, 15 * ps})
    {
        const VictimTransition v = victim(40 * ps, wire);
        for (const bool late : {true, false})
        {
            const Delta d = crosstalk_delta(v, both, late);
            const double sign = late ? 1 : -1;
            EXPECT_GT(sign * d.delay, 0);
            EXPECT_GE(sign * d.slew, 0);
            for (const SwitchingAggressor &one : both)
                EXPECT_GT(sign * d.delay, sign * crosstalk_delta(v, std::span(&one, 1), late).delay);
            ASSERT_EQ(d.starts.size(), 2u);
            EXPECT_NEAR(d.starts[0] + a.noise.peak_time, d.starts[1] + b.noise.peak_time, 1e-3 * ps) << "their peaks are together";
        }
        // Slew and delay stay in proportion when everything is slower.
        const Neighbour slow_a{2 * ff, 40 * ps}, slow_b{1 * ff, 60 * ps};
        const SwitchingAggressor slow[] = {slow_a.with(always), slow_b.with(always, 1.2)};
        VictimTransition slower = victim(80 * ps, 2 * wire);
        EXPECT_NEAR(crosstalk_delta(slower, slow, true).delay, 2 * crosstalk_delta(v, both, true).delay, 1 * ps);
    }
}

// How many small neighbours count: all of one, three deviations of many, and never more than there are.
TEST(CrosstalkDelta, ChancePart)
{
    EXPECT_NEAR(chance_part(1, 1, 0.1), 1, 1e-15);
    EXPECT_NEAR(chance_part(1, 0.01, 0.1), 0.1 + 3 * 0.3 * 0.1, 1e-15); // a hundred alike
    EXPECT_NEAR(chance_part(0.5, 0.005, 0.1), 0.05 + 3 * 0.3 * std::sqrt(0.005), 1e-15);
    EXPECT_EQ(chance_part(1, 0.01, 1), 1);
    EXPECT_EQ(chance_part(1, 1, 0.5), 1);
    EXPECT_EQ(chance_part(1, 1, 0), 0);
    EXPECT_EQ(chance_part(0, 0, 0.1), 0);
}

// Small neighbours together do what one with as much of their coupling as counts would, and only those
// that may switch then count.
TEST(CrosstalkDelta, SmallNeighboursTogether)
{
    const Neighbour a{2 * ff, 20 * ps}, b{1 * ff, 30 * ps};
    const VictimTransition v = victim(40 * ps, 10 * ps);
    const std::vector<SwitchingWindow> far{{900 * ps, 1200 * ps}};
    for (const bool late : {true, false})
    {
        SCOPED_TRACE(late);
        const auto together = [&](std::span<const SmallNeighbour> small, double chance)
        {
            SwitchingAggressor x = b.with({});
            x.small = small;
            x.chance = chance;
            const SwitchingAggressor both[] = {a.with(always), x};
            return crosstalk_delta(v, both, late);
        };
        const auto as_one = [&](double part)
        {
            const SwitchingAggressor both[] = {a.with(always), b.with(always, part)};
            return crosstalk_delta(v, both, late);
        };
        std::vector<SmallNeighbour> small(20, {0.05, always});
        const double all = 0.1 + 3 * 0.3 * 0.05 * std::sqrt(20), half = 0.05 + 3 * 0.3 * 0.05 * std::sqrt(10);
        const Delta d = together(small, 0.1);
        EXPECT_NEAR(d.parts[1], all, 1e-12);
        EXPECT_EQ(d.parts[0], 1);
        EXPECT_NEAR(d.delay, as_one(all).delay, 1e-6 * ps);
        EXPECT_NEAR(d.slew, as_one(all).slew, 1e-6 * ps);
        EXPECT_NEAR(together(small, 1).delay, as_one(1).delay, 1e-6 * ps);
        for (std::size_t i = 0; i < 10; ++i)
            small[i].windows = far;
        EXPECT_NEAR(together(small, 0.1).delay, as_one(half).delay, 1e-6 * ps);
        EXPECT_NEAR(together(small, 0.1).parts[1], half, 1e-12);
        for (SmallNeighbour &one : small)
            one.windows = far;
        const Delta alone = together(small, 0.1);
        const SwitchingAggressor only = a.with(always);
        EXPECT_NEAR(alone.delay, crosstalk_delta(v, std::span(&only, 1), late).delay, 1e-6 * ps);
        EXPECT_TRUE(std::isnan(alone.starts[1]));
        // One that may only switch a little off the worst time counts for a little less.
        double last = together(std::vector<SmallNeighbour>{{1.0, always}}, 0.1).delay;
        for (const double away : {200, 400, 1000})
        {
            const std::vector<SwitchingWindow> soon{late ? SwitchingWindow{-1000 * ps, (150 - away) * ps} : SwitchingWindow{(away - 150) * ps, 1000 * ps}};
            const double now = together(std::vector<SmallNeighbour>{{1.0, soon}}, 0.1).delay;
            EXPECT_LE(late ? now : -now, (late ? last : -last) + 0.01 * ps) << away;
            // Alone it is what it would be on its own.
            const SwitchingAggressor own[] = {a.with(always), b.with(soon)};
            EXPECT_EQ(now, crosstalk_delta(v, own, late).delay) << away;
            last = now;
        }
        EXPECT_NEAR(last, alone.delay, 1e-3 * ps);
    }
}

// Nothing couples, nothing switches in time, or only much too early or late.
TEST(CrosstalkDelta, NoEffect)
{
    const Neighbour a{2 * ff, 20 * ps};
    const Pulse none;
    const VictimTransition v = victim(40 * ps, 10 * ps);
    const std::vector<SwitchingWindow> early{{-900 * ps, -600 * ps}}, late{{900 * ps, 1200 * ps}};
    for (bool l : {false, true})
    {
        for (const SwitchingAggressor &x : {a.with({}), SwitchingAggressor{.pulse = &none, .windows = always}, a.with(always, 0), a.with(early), a.with(late)})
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
    const SwitchingAggressor x = a.with(again);
    EXPECT_GT(crosstalk_delta(v, std::span(&x, 1), true).delay, 0);
}

// The wider the window the larger the change, up to that of a free one.
TEST(CrosstalkDelta, HonoursWindows)
{
    const Neighbour a{3 * ff, 20 * ps};
    const VictimTransition v = victim(40 * ps, 10 * ps);
    const SwitchingAggressor free = a.with(always);
    for (bool late : {true, false})
    {
        const double most = std::abs(crosstalk_delta(v, std::span(&free, 1), late).delay);
        double last = 0;
        for (double w = -60; w <= 60; w += 5)
        {
            // Late: the aggressor may start up to w; early: from -w on.
            const std::vector<SwitchingWindow> window{late ? SwitchingWindow{-200 * ps, w * ps} : SwitchingWindow{-w * ps, 200 * ps}};
            const SwitchingAggressor x = a.with(window);
            const double d = std::abs(crosstalk_delta(v, std::span(&x, 1), late).delay);
            EXPECT_GE(d, last - 0.01 * most) << w;
            last = d;
        }
        EXPECT_NEAR(last, most, 0.01 * most);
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
        const Neighbour a{uniform(0.5, 3) * ff, uniform(10, 60) * ps}, b{uniform(0.5, 2) * ff, uniform(10, 60) * ps};
        const VictimTransition v = victim(uniform(10, 80) * ps, uniform(0, 1) < 0.3 ? 0 : uniform(2, 30) * ps);
        const double a_first = uniform(-60, 60) * ps, b_first = uniform(-60, 60) * ps;
        const std::vector<SwitchingWindow> wa{{a_first, a_first + uniform(0, 40) * ps}}, wb{{b_first, b_first + uniform(0, 40) * ps}};
        const SwitchingAggressor both[] = {a.with(wa), b.with(wb)};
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
            // What the chosen alignment does, and hardly less than any other: a pair whose
            // windows are apart may do a little more when their peaks aren't nearest.
            const double tolerance = 0.3 * ps;
            EXPECT_GE((late ? 1 : -1) * (quiet + d.delay - worst), -tolerance - 0.1 * std::abs(d.delay));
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
    const Neighbour a{4 * ff, 40 * ps};
    const VictimTransition v = victim(40 * ps);
    ASSERT_GT(a.noise.peak_time, crossing(v, 1 - settled_fraction));
    const std::vector<SwitchingWindow> now{{0, 0}};
    const SwitchingAggressor x = a.with(now);
    const double starts[] = {0};
    for (const bool late : {true, false})
    {
        const Delta d = crosstalk_delta(v, std::span(&x, 1), late);
        EXPECT_GT(late ? d.delay : -d.delay, 1 * ps);
        EXPECT_NEAR(crossing(v, 0.5) + d.delay, sampled(v, std::span(&x, 1), starts, late, 0.5), 0.05 * ps);
        EXPECT_EQ(d.starts[0], 0);
    }
}

// Noise large enough to undo the whole transition still gives a finite
// change: a settled net's noise is a glitch, not a delay.
TEST(CrosstalkDelta, HugeNoiseIsBounded)
{
    const Neighbour a{9 * ff, 5 * ps};
    const VictimTransition v = victim(40 * ps, 10 * ps);
    const SwitchingAggressor x = a.with(always, 1.5);
    const Delta late = crosstalk_delta(v, std::span(&x, 1), true), early = crosstalk_delta(v, std::span(&x, 1), false);
    // The driver has all the charge to replace, from when the net had nearly settled.
    EXPECT_GT(late.delay, 0.9 * 1.5 / v.driver.rate());
    EXPECT_LT(late.delay, crossing(v, 1 - settled_fraction) - crossing(v, 0.5) + 1.5 / v.driver.rate());
    EXPECT_LT(early.delay, 0);
    EXPECT_GT(early.delay, -crossing(v, 0.5) - a.noise.times.back());
    EXPECT_LE(early.slew, 0);
}

// The slower its neighbours, the less they do to a fast net: down to an ideal driver's.
TEST(CrosstalkDelta, SlowNeighbourOfAFastNet)
{
    for (const bool late : {true, false})
        for (const double ramp : {20.0, 3.0, 1.0, 0.1, 1e-3, 1e-6})
        {
            SCOPED_TRACE(ramp);
            const Neighbour slow{2 * ff, 5000 * ps};
            const SwitchingAggressor x = slow.with(always);
            // Noise that lasts 5 ns is hardly there: 0.2 of the swing in that time.
            const Delta d = crosstalk_delta(victim(ramp * ps), std::span(&x, 1), late);
            EXPECT_GE(late ? d.delay : -d.delay, 0);
            EXPECT_LT(std::abs(d.delay), 0.01 * ramp * ps + 1e-3 * ps);
            EXPECT_LT(std::abs(d.slew), 0.01 * ramp * ps + 0.01 * ps);
        }
}

// And much faster ones do as much as their charge.
TEST(CrosstalkDelta, FastNeighbourOfASlowNet)
{
    for (const bool late : {true, false})
        for (const double ramp : {100.0, 1.0, 1e-3, 0.0})
        {
            SCOPED_TRACE(ramp);
            const Neighbour fast{2 * ff, ramp * ps};
            const SwitchingAggressor x = fast.with(always);
            const double delay = std::abs(crosstalk_delta(victim(5000 * ps), std::span(&x, 1), late).delay);
            EXPECT_GT(delay, 0.8 * 0.2 * 5000 * ps);
            EXPECT_LT(delay, 1.1 * 0.2 * 5000 * ps);
        }
}

// A driver without a transition time takes noise away at once: what is left is what the
// wire's resistance keeps at the receiver.
TEST(CrosstalkDelta, IdealDriver)
{
    const std::vector<double> caps{0, farads};
    const std::vector<std::uint32_t> a{0}, b{1}, receiver{1};
    const std::vector<double> ohms{1000};
    const auto solver = VictimSolver::of({.node_count = 2, .resistors = {.a = a, .b = b, .ohms = ohms}, .caps = caps, .driver = 0, .driver_ohms = 0});
    ASSERT_TRUE(solver);
    const std::vector<Injection> at{{1, 2 * ff}};
    const Pulse noise = solver->noise(at, 10 * ps, receiver)->front();
    const VictimTransition v{.wire = WireModel::elmore(tau), .ramp = 0, .at = middle};
    const std::vector<SwitchingWindow> window{{-4 * ps, -4 * ps}};
    const SwitchingAggressor x{.pulse = &noise, .ramp = 10 * ps, .share = 0.2, .swing = 1, .windows = window};
    for (const bool late : {true, false})
    {
        const Delta d = crosstalk_delta(v, std::span(&x, 1), late);
        const double t = crossing(v, 0.5) + d.delay;
        EXPECT_GT(late ? d.delay : -d.delay, 0.5 * ps);
        EXPECT_NEAR(v.wire.response(t, 0) + (late ? -1 : 1) * noise.at(t + 4 * ps), 0.5, 1e-3);
    }
}

// The same with a driver: noise at the far end of a wire is more than at the driver.
TEST(CrosstalkDelta, WireKeepsNoise)
{
    const std::vector<double> caps{farads / 2, farads / 2};
    const std::vector<std::uint32_t> a{0}, b{1}, receivers{0, 1};
    const std::vector<double> ohms{2000};
    const auto solver = VictimSolver::of({.node_count = 2, .resistors = {.a = a, .b = b, .ohms = ohms}, .caps = caps, .driver = 0, .driver_ohms = 1000});
    ASSERT_TRUE(solver);
    const std::vector<Injection> at{{1, 2 * ff}};
    const auto noise = *solver->noise(at, 10 * ps, receivers);
    for (const bool late : {true, false})
    {
        const auto delta = [&](const Pulse &pulse)
        {
            const SwitchingAggressor x{.pulse = &pulse, .ramp = 10 * ps, .share = 0.2, .swing = 1, .windows = always};
            return std::abs(crosstalk_delta(victim(30 * ps, 10 * ps), std::span(&x, 1), late).delay);
        };
        EXPECT_GT(delta(noise[1]), 1.1 * delta(noise[0]));
    }
}
