// Cells as current sources (STA-052, plan §5.7.5): the numbers against closed
// forms, a linear driver whose answer is known and fine numeric steps, then
// whole nets through the engine.

#include "current_library.hpp"
#include "delaycalc/current_source.hpp"
#include "delaycalc/wire.hpp"
#include "model/analysis.hpp"
#include "report/delay_calculation.hpp"
#include "rc_timing.hpp"
#include "search/paths.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>

namespace
{
    using namespace sta::delaycalc;
    using sta::netlist::Index;
    using sta::parasitics::PiModel;
    using sta::test::RcTiming;

    constexpr double ns = 1e-9, ps = 1e-12, pf = 1e-12, ff = 1e-15;
    using Kind = le::LibertyTableKind;

    void near_rel(double actual, double expected, double rel) { EXPECT_NEAR(actual, expected, std::abs(expected) * rel + 1e-20); }

    // Current waveforms by hand: one for each slew and load.
    struct Waveforms
    {
        std::vector<double> slews{0.1 * ns}, loads{10 * ff};
        std::vector<double> references;
        std::vector<unsigned int> offsets{0};
        std::vector<double> times, currents;

        void add(double reference, const std::vector<double> &at, const std::vector<double> &amps)
        {
            references.push_back(reference);
            times.insert(times.end(), at.begin(), at.end());
            currents.insert(currents.end(), amps.begin(), amps.end());
            offsets.push_back(static_cast<unsigned int>(times.size()));
        }
        le::liberty::CompiledTable compiled(bool load_first = false) const
        {
            using V = le::LibertyTableVariable;
            const auto shared = []<class T>(const std::vector<T> &v) { return le::SharedArray<T>(v); };
            le::LibertyTableData d;
            d.kind = Kind::OUTPUT_CURRENT_RISE;
            d.variable_1 = load_first ? V::TOTAL_OUTPUT_NET_CAPACITANCE : V::INPUT_NET_TRANSITION;
            d.variable_2 = load_first ? V::INPUT_NET_TRANSITION : V::TOTAL_OUTPUT_NET_CAPACITANCE;
            d.variable_3 = V::TIME;
            d.index_1 = shared(load_first ? loads : slews);
            d.index_2 = shared(load_first ? slews : loads);
            d.reference_times = shared(references);
            d.vector_offsets = shared(offsets);
            d.times = shared(times);
            d.currents = shared(currents);
            return le::liberty::CompiledTable(d);
        }
    };

    // A source that rises over `ramp`, `lag` after the input, behind a resistor: into
    // any load what it gives is known by fine steps.
    struct Resistor
    {
        double ohms = 2000, lag = 20 * ps, ramp = 0;

        // When the voltage in front of the wire, and the one behind it, pass each fraction.
        std::array<std::vector<double>, 2> passes(const PiModel &pi, const std::vector<double> &fractions) const
        {
            const bool lumped = !(pi.r > 0);
            const double near_farads = lumped ? pi.total() : pi.c_near;
            const double fastest = lumped ? ohms * near_farads : std::min(ohms * near_farads, pi.r * pi.c_far), slowest = ohms * pi.total() + pi.r * pi.c_far + ramp;
            const double dt = std::min(fastest / 20, slowest / 20000);
            const auto source = [&](double t) { return ramp > 0 ? std::min(1.0, t / ramp) : 1.0; };
            const auto slope = [&](double t, double n, double f)
            {
                const double through = lumped ? 0.0 : (n - f) / pi.r;
                return std::pair(((source(t) - n) / ohms - through) / near_farads, lumped ? 0.0 : through / pi.c_far);
            };
            std::array<std::vector<double>, 2> at;
            double near = 0, far = 0;
            for (double t = 0; at[0].size() < fractions.size() || (!lumped && at[1].size() < fractions.size()); t += dt)
            {
                // The middle of each step, by half steps.
                const auto [n1, f1] = slope(t, near, far);
                const auto [n2, f2] = slope(t + dt / 2, near + n1 * dt / 2, far + f1 * dt / 2);
                const double before[2] = {near, far};
                near += n2 * dt;
                far += f2 * dt;
                const double after[2] = {near, far};
                for (int k : {0, 1})
                    while (at[k].size() < fractions.size() && after[k] >= fractions[at[k].size()])
                        at[k].push_back(lag + t + dt * (fractions[at[k].size()] - before[k]) / (after[k] - before[k]));
            }
            return at;
        }
        CurrentTable table() const
        {
            Waveforms w;
            w.loads = {0.5 * ff, 2 * ff, 5 * ff, 10 * ff, 20 * ff, 50 * ff, 100 * ff};
            std::vector<double> fractions;
            for (int k = 0; k <= 400; ++k)
                fractions.push_back(-std::expm1(-0.02 * k)); // to e^-8
            for (const double c : w.loads)
            {
                // Its charge is its voltage, so the current is straight from one middle to the next.
                const std::vector<double> passed = passes({.c_near = c}, fractions)[0];
                std::vector<double> at, amps;
                for (std::size_t k = 0; k < passed.size(); ++k)
                {
                    const double t = passed[k] - lag;
                    at.push_back(1 * ns + passed[k]);
                    amps.push_back(((ramp > 0 ? std::min(1.0, t / ramp) : 1.0) - fractions[k]) / ohms);
                }
                w.add(1 * ns, at, amps);
            }
            return *CurrentTable::of(w.compiled(), rise);
        }
    };

    struct Exact
    {
        double delay, slew, far_delay, far_slew;
    };
    Exact exact(const Resistor &r, const PiModel &pi)
    {
        const auto at = r.passes(pi, {0.2, 0.5, 0.8});
        return {at[0][1], (at[0][2] - at[0][0]) / 0.6, at[1][1] - at[0][1], (at[1][2] - at[1][0]) / 0.6};
    }

    // The library's own thresholds: 50 %, and 20 to 80 %.
    const Thresholds standard = Thresholds::of(nullptr);
    const LoadFractions middle{.delay = 0.5, .lower = 0.2, .upper = 0.8};

    Wave ramp_wave(double ramp)
    {
        Wave w;
        w.given = true;
        for (std::size_t k = 0; k < wave_points; ++k)
            w.at[k] = static_cast<float>((wave_fractions[k] - 0.5) * ramp);
        return w;
    }
}

// The charge of a triangle, half done where its two sides say.
TEST(CurrentSource, TimesOfAFractionOfTheCharge)
{
    Waveforms w;
    // Up to 0.4 of its width, then down: the fraction f² / 0.4, then 1 - (1 - f)² / 0.6.
    w.add(3 * ns, {3 * ns + 10 * ps, 3 * ns + 50 * ps, 3 * ns + 110 * ps}, {0, 1e-4, 0});
    const auto table = CurrentTable::of(w.compiled(), rise);
    ASSERT_TRUE(table);
    const WaveTimes t = table->times(0.1 * ns, 10 * ff);
    for (std::size_t k = 0; k < wave_points; ++k)
    {
        const double p = wave_fractions[k], f = p <= 0.4 ? std::sqrt(0.4 * p) : 1 - std::sqrt(0.6 * (1 - p));
        near_rel(t[k], 10 * ps + f * 100 * ps, 1e-6);
    }
    // The same table with its axes the other way round.
    const auto swapped = CurrentTable::of(w.compiled(true), rise);
    ASSERT_TRUE(swapped);
    EXPECT_EQ(swapped->times(0.1 * ns, 10 * ff), t);
    // Between the samples, straight.
    near_rel(time_at(t, 0.55), (t[7] + t[8]) / 2, 1e-9);
    EXPECT_EQ(time_at(t, 0), t.front());
    EXPECT_EQ(time_at(t, 1), t.back());
}

// The input can push charge back first, and the current can stop well before
// the last sample or go on past a rail.
TEST(CurrentSource, ChargeThatGoesBack)
{
    Waveforms w;
    w.add(0, {0, 10 * ps, 20 * ps, 60 * ps}, {0, -1e-5, 0, 0});
    EXPECT_FALSE(CurrentTable::of(w.compiled(), rise)); // the wrong way altogether
    Waveforms back;
    back.add(0, {0, 10 * ps, 20 * ps, 30 * ps, 130 * ps, 140 * ps}, {0, -1e-5, 0, 1e-4, 1e-4, 0});
    const auto table = CurrentTable::of(back.compiled(), rise);
    ASSERT_TRUE(table);
    const WaveTimes t = table->times(0.1 * ns, 10 * ff);
    EXPECT_TRUE(std::ranges::is_sorted(t));
    EXPECT_GE(t[0], 19.999 * ps);
    // All of it: -0.1 and then 11 (in fC · 100). Half of that, 5.45, is 5.55 from 20 ps.
    near_rel(t[7], 30 * ps + (5.55 - 0.5) * 10 * ps, 1e-6);
}

TEST(CurrentSource, RefusesWhatIsNoTransition)
{
    const auto usable = [](const Waveforms &w, int rf = rise) { return CurrentTable::of(w.compiled(), rf).has_value(); };
    Waveforms good;
    good.add(0, {0, 10 * ps}, {1e-4, 1e-4});
    EXPECT_TRUE(usable(good));
    EXPECT_FALSE(usable(good, fall));
    Waveforms missing = good;
    missing.loads = {10 * ff, 20 * ff};
    missing.add(0, {}, {});
    EXPECT_FALSE(usable(missing));
    Waveforms backwards;
    backwards.add(0, {10 * ps, 0}, {1e-4, 1e-4});
    EXPECT_FALSE(usable(backwards));
    Waveforms one;
    one.add(0, {10 * ps}, {1e-4});
    EXPECT_FALSE(usable(one));
    Waveforms axis = good;
    axis.loads = {20 * ff, 10 * ff};
    axis.add(0, {0, 10 * ps}, {1e-4, 1e-4});
    EXPECT_FALSE(usable(axis));
    // A delay table has none.
    EXPECT_FALSE(CurrentTable::of(le::liberty::CompiledTable(le::LibertyTableData{}), rise));
}

// Between slews and loads the times are those of a delay table; past the ends
// they go on, but never cross.
TEST(CurrentSource, InterpolatesAsATableDoes)
{
    Waveforms w;
    w.slews = {0.1 * ns, 0.2 * ns};
    w.loads = {10 * ff, 30 * ff};
    const auto start = [](double s, double c) { return 0.2 * s + 0.5 * ps / ff * c; };
    const auto width = [](double s, double c) { return 0.1 * s + 2 * ps / ff * c; };
    for (const double s : w.slews)
        for (const double c : w.loads)
            w.add(s, {s + start(s, c), s + start(s, c) + width(s, c)}, {1e-4, 1e-4});
    const auto table = CurrentTable::of(w.compiled(), rise);
    ASSERT_TRUE(table);
    for (const auto &[s, c] : {std::pair{0.13 * ns, 17 * ff}, {0.2 * ns, 30 * ff}, {0.3 * ns, 50 * ff}, {0.05 * ns, 8 * ff}})
        for (std::size_t k = 0; k < wave_points; ++k)
            near_rel(table->times(s, c)[k], start(s, c) + wave_fractions[k] * width(s, c), 1e-6);
    EXPECT_EQ(table->beyond(0.15 * ns, 20 * ff), 0);
    near_rel(table->beyond(0.3 * ns, 20 * ff), 1, 1e-9);
    near_rel(table->beyond(0.15 * ns, 0), 0.5, 1e-9);
    // Its width would be less than nothing there.
    EXPECT_TRUE(std::ranges::is_sorted(table->times(0, -10 * ff)));
}

// A lumped load, before and after the threshold: each part of the waveform is
// the one of its own capacitance.
TEST(CurrentSource, ReceiversChangeAtTheThreshold)
{
    const Resistor r;
    const CurrentTable table = r.table();
    const auto passed = [&](double fraction, double c) { return -std::log(1 - fraction) * r.ohms * c; };
    const auto at = [&](double before, double after) { return arc_delay(table, standard, rise, rise, 0.1 * ns, {.c_near = before}, {.c_near = after}, nullptr); };
    const LoadedArcDelay same = at(20 * ff, 20 * ff);
    EXPECT_TRUE(same.from_currents);
    near_rel(same.delay, r.lag + passed(0.5, 20 * ff), 1e-3);
    near_rel(same.slew, (passed(0.8, 20 * ff) - passed(0.2, 20 * ff)) / 0.6, 1e-3);
    // Only what comes before the threshold sets the delay.
    const LoadedArcDelay more = at(20 * ff, 50 * ff);
    EXPECT_EQ(more.delay, same.delay);
    near_rel(more.slew, (passed(0.5, 20 * ff) - passed(0.2, 20 * ff) + passed(0.8, 50 * ff) - passed(0.5, 50 * ff)) / 0.6, 2e-3);
    EXPECT_EQ(more.ceff_delay, 20 * ff);
    EXPECT_EQ(more.ceff_slew, 50 * ff);
    const LoadedArcDelay less = at(50 * ff, 20 * ff);
    near_rel(less.delay, r.lag + passed(0.5, 50 * ff), 1e-3);
    near_rel(less.slew, (passed(0.5, 50 * ff) - passed(0.2, 50 * ff) + passed(0.8, 20 * ff) - passed(0.5, 20 * ff)) / 0.6, 2e-3);
}

TEST(CurrentSource, LimitsOfTheWire)
{
    const Resistor r;
    const CurrentTable table = r.table();
    const auto at = [&](const PiModel &pi) { return arc_delay(table, standard, rise, rise, 0.1 * ns, pi, pi, nullptr); };
    const LoadedArcDelay all = at({.c_near = 20 * ff}), near = at({.c_near = 5 * ff});
    const LoadedArcDelay open = at({.c_near = 5 * ff, .r = 1e-3, .c_far = 15 * ff}), shielded = at({.c_near = 5 * ff, .r = 1e9, .c_far = 15 * ff});
    near_rel(open.delay, all.delay, 1e-6);
    near_rel(open.slew, all.slew, 1e-6);
    near_rel(shielded.delay, near.delay, 1e-3);
    near_rel(shielded.slew, near.slew, 1e-3);
    EXPECT_TRUE(open.converged && shielded.converged);
}

// A resistor into a pi load has an exact answer, for a source that steps and
// for slow ones, whose current depends on the time as well as the voltage.
TEST(CurrentSource, CloseToALinearDriver)
{
    for (const double ramp : {0.0, 30 * ps, 150 * ps})
    {
        SCOPED_TRACE(ramp);
        std::mt19937 random(7);
        std::uniform_real_distribution<double> u(0, 1);
        double worst[4] = {}, total[4] = {}, ramp_total[4] = {};
        constexpr int cases = 100;
        const Resistor r{.ramp = ramp};
        const CurrentTable table = r.table();
        for (int i = 0; i < cases; ++i)
        {
            const PiModel pi{.c_near = (2 + 18 * u(random)) * ff, .r = 100 * std::pow(60, u(random)), .c_far = (2 + 38 * u(random)) * ff};
            Wave wave;
            const LoadedArcDelay got = arc_delay(table, standard, rise, rise, 0.1 * ns, pi, pi, &wave);
            ASSERT_TRUE(got.converged);
            ASSERT_TRUE(wave.given);
            const WireModel far = WireModel::elmore(pi.r * pi.c_far);
            const WireTiming load = wire_timing(far, wave, middle), as_ramp = wire_timing(far, got.slew, 0.5, middle);
            const Exact e = exact(r, pi);
            const double whole = e.delay + e.far_delay;
            const double off[4] = {std::abs(got.delay - e.delay) / whole, std::abs(got.slew - e.slew) / e.slew, std::abs(got.delay + load.delay - whole) / whole,
                                   std::abs(load.slew - e.far_slew) / e.far_slew};
            const double ramp_off[4] = {off[0], off[1], std::abs(got.delay + as_ramp.delay - whole) / whole, std::abs(as_ramp.slew - e.far_slew) / e.far_slew};
            for (int k = 0; k < 4; ++k)
            {
                worst[k] = std::max(worst[k], off[k]);
                total[k] += off[k] / cases;
                ramp_total[k] += ramp_off[k] / cases;
            }
        }
        std::cout << "cell delay, slew, delay to the load, slew there: mean % " << 100 * total[0] << " " << 100 * total[1] << " " << 100 * total[2] << " " << 100 * total[3] << ", worst "
                  << 100 * worst[0] << " " << 100 * worst[1] << " " << 100 * worst[2] << " " << 100 * worst[3] << "; with a ramp into the wire, mean " << 100 * ramp_total[2] << " "
                  << 100 * ramp_total[3] << "\n";
        for (int k = 0; k < 4; ++k)
        {
            EXPECT_LT(total[k], 0.02) << k;
            // (The worst are where the wire holds the voltage back between two fractions.)
            EXPECT_LT(worst[k], 0.16) << k;
        }
        // The waveform is worth having.
        EXPECT_LT(total[2], ramp_total[2]);
        EXPECT_LT(total[3], ramp_total[3]);
    }
}

// A wire driven by a waveform: a ramp gives what a ramp does, and any other
// what fine steps give.
TEST(CurrentSource, WireBehindAWaveform)
{
    const std::vector<WireMoments> wires{{30 * ps, 900 * ps * ps, 27000 * ps * ps * ps}, {30 * ps, 700 * ps * ps, 15000 * ps * ps * ps}, {10 * ps, 300 * ps * ps, 12000 * ps * ps * ps}, {}};
    for (const WireMoments &m : wires)
    {
        const WireModel model = WireModel::of(m);
        SCOPED_TRACE(wire_fit_name(model.fit));
        for (const double ramp : {5 * ps, 60 * ps, 800 * ps})
        {
            const WireTiming a = wire_timing(model, ramp_wave(ramp), middle), b = wire_timing(model, ramp, 0.5, middle);
            EXPECT_NEAR(a.delay, b.delay, 1e-6 * (ramp + m.m1));
            EXPECT_NEAR(a.slew, b.slew, 3e-6 * (ramp + m.m1));
        }
        // An uneven one.
        Wave wave;
        wave.given = true;
        for (std::size_t k = 0; k < wave_points; ++k)
            wave.at[k] = static_cast<float>(-40 * ps * std::log(1.02 - wave_fractions[k]) - 30 * ps);
        const WaveTimes times = wave.times();
        const double dt = 0.002 * ps;
        double pole[2] = {}, at[3] = {no_value, no_value, no_value}, before = 0;
        std::size_t piece = 0;
        for (double t = times.front(); at[2] != at[2]; t += dt)
        {
            const double now = t + dt / 2;
            while (piece + 1 < wave_points && times[piece + 1] <= now)
                ++piece;
            const double driven = piece + 1 == wave_points ? 1
                                                           : wave_fractions[piece] + (wave_fractions[piece + 1] - wave_fractions[piece]) * (now - times[piece]) / (times[piece + 1] - times[piece]);
            double volts = model.poles ? 0 : driven;
            for (int i = 0; i < model.poles; ++i)
            {
                pole[i] += (driven - pole[i]) * -std::expm1(-dt / model.tau[i]);
                volts += model.k[i] * pole[i];
            }
            const double levels[] = {middle.lower, middle.delay, middle.upper};
            for (int l = 0; l < 3; ++l)
                if (at[l] != at[l] && volts >= levels[l])
                    at[l] = t + dt * (levels[l] - before) / (volts - before);
            before = volts;
        }
        const WireTiming got = wire_timing(model, wave, middle);
        EXPECT_NEAR(got.delay, at[1], 0.01 * ps);
        EXPECT_NEAR(got.slew, (at[2] - at[0]) / 0.6, 0.02 * ps);
    }
    // Two samples at the same time: a step up between them.
    Wave step = ramp_wave(0);
    near_rel(wire_timing(WireModel::elmore(10 * ps), step, middle).delay, 10 * ps * std::log(2.0), 1e-6);
}

// More capacitance on a node, in the driver's admittance to first order,
// against the network with it in place.
TEST(CurrentSource, MoreCapacitanceBehindAWire)
{
    const std::vector<std::uint32_t> a{0, 1, 1}, b{1, 2, 3};
    const std::vector<double> ohms{500, 800, 1500};
    const sta::parasitics::Resistors resistors{.a = a, .b = b, .ohms = ohms};
    const std::vector<double> caps{3 * ff, 5 * ff, 6 * ff, 9 * ff};
    const auto pi_of = [&](const std::vector<double> &c)
    { return sta::parasitics::pi_model(sta::parasitics::admittance(*sta::parasitics::moments(4, resistors, c, 0), c)); };
    const auto m = *sta::parasitics::moments(4, resistors, caps, 0);
    const PiModel base = pi_of(caps);
    for (const std::uint32_t k : {0u, 2u, 3u})
        for (const double more : {0.05 * ff, -0.05 * ff})
        {
            std::vector<double> with = caps;
            with[k] += more;
            const PiModel exact = pi_of(with);
            const PiModel got = with_more(base, {.y1 = more, .y2 = -2 * m.m1[k] * more, .y3 = (m.m1[k] * m.m1[k] + 2 * m.m2[k]) * more});
            near_rel(got.total(), exact.total(), 1e-9);
            // What is left is of second order.
            EXPECT_LT(std::abs(got.r - exact.r), 0.05 * std::abs(exact.r - base.r) + 1e-6 * base.r);
            EXPECT_LT(std::abs(got.c_far - exact.c_far), 0.05 * std::abs(exact.c_far - base.c_far) + 1e-6 * base.c_far);
        }
    EXPECT_DOUBLE_EQ(with_more({.c_near = 5 * ff}, {.y1 = 1 * ff}).total(), 6 * ff);
    EXPECT_EQ(with_more({.c_near = 5 * ff}, {.y1 = -9 * ff}).total(), 0.0);
}

namespace
{
    // The chain in -> u1 -> n1 -> u2 -> n2 -> u3 (INV_X2) -> n3 -> u4 -> out
    // with a library that has currents.
    struct CurrentTiming : RcTiming
    {
        explicit CurrentTiming(const sta::test::CurrentLibrary &options = {}, const std::string &design = "chain", const std::string &text = {})
            : RcTiming(design, text, {sta::test::with_currents(sta::test::standard_library(), options)})
        {
            option("delay_calc_model", "ccs");
        }
        std::shared_ptr<const DelayCalc> tables()
        {
            option("delay_calc_model", "nldm");
            const auto out = calc();
            option("delay_calc_model", "ccs");
            return out;
        }
    };
    // The library with variation (LVF), by the name of the usual one, which it takes the place of.
    std::string varied_library()
    {
        std::ifstream in(sta::test::liberty_data_dir / "sta_tt_0p9v_ocv.lib");
        std::string text{std::istreambuf_iterator<char>(in), {}};
        const std::string name = "library (sta_tt_0p9v_ocv)";
        EXPECT_NE(text.find(name), std::string::npos);
        return text.replace(text.find(name), name.size(), "library (sta_tt_0p9v)");
    }
    const std::pair<const char *, const char *> chain_arcs[] = {{"u1/A", "u1/Z"}, {"u2/A", "u2/Z"}, {"u3/A", "u3/Z"}, {"u4/A", "u4/Z"}};

    // The most the cells' delays and transitions differ, of the first.
    double difference(const CurrentTiming &f, const DelayCalc &a, const DelayCalc &b)
    {
        double most = 0;
        for (const auto &[from, to] : chain_arcs)
            for (int mm : {early, late})
                for (int out : {rise, fall})
                {
                    const EdgeTiming &x = f.edge(from, to, a), &y = f.edge(from, to, b);
                    most = std::max({most, std::abs(y.delay[mm][1 - out][out] / x.delay[mm][1 - out][out] - 1), std::abs(y.slew[mm][1 - out][out] / x.slew[mm][1 - out][out] - 1)});
                }
        return most;
    }
}

// Into capacitances alone the currents give the delay tables they belong to.
TEST(CurrentSourceDesign, LumpedLoadsGiveTheTables)
{
    for (const bool curved : {false, true})
    {
        SCOPED_TRACE(curved);
        CurrentTiming f({.curved = curved});
        ASSERT_TRUE(f.run("set_load 0.02 [get_ports out]"));
        f.wire("n2", "u2/Z", "u3/A", 5, 0, 7);
        const auto tables = f.tables(), currents = f.calc();
        ASSERT_TRUE(tables && currents);
        EXPECT_EQ(currents->stats().current_edges, 4u);
        EXPECT_EQ(currents->stats().table_edges, 0u);
        EXPECT_EQ(tables->stats().current_edges + tables->stats().table_edges, 0u);
        const double off = difference(f, *tables, *currents);
        EXPECT_GT(off, 0);
        EXPECT_LT(off, 0.002);
        // Without RC on the net nothing needs the waveform.
        EXPECT_EQ(currents->wave(f.vertex("u1/Z", *currents), late, rise), nullptr);
        EXPECT_NE(currents->wave(f.vertex("u2/Z", *currents), late, rise), nullptr);
        EXPECT_EQ(f.reported("STA-DLY-010"), 0u);
    }
}

// Behind a wire: near the tables' answer, and the load follows the waveform.
TEST(CurrentSourceDesign, WiresGetTheWaveform)
{
    CurrentTiming f({.curved = true});
    f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    const auto tables = f.tables(), currents = f.calc();
    ASSERT_TRUE(tables && currents);
    // Through one capacitance the driver never sees that the wire holds the end of its
    // transition back.
    EXPECT_GT(f.edge("u1/A", "u1/Z", *currents).slew[late][fall][rise], 1.3 * f.edge("u1/A", "u1/Z", *tables).slew[late][fall][rise]);
    const auto z = f.vertex("u1/Z", *currents);
    EXPECT_EQ(tables->wave(z, late, rise), nullptr);
    const Wave *wave = currents->wave(z, late, rise);
    ASSERT_TRUE(wave);
    // It is the one of the slew kept.
    const WaveTimes times = wave->times();
    near_rel((time_at(times, 0.8) - time_at(times, 0.2)) / 0.6, currents->slew(z, late, rise), 1e-6);
    const EdgeTiming &net = f.edge("u1/Z", "u2/A", *currents);
    const WireTiming expected = wire_timing(currents->wire_model(f.edge_id("u1/Z", "u2/A", *currents), late, rise), *wave, middle);
    EXPECT_EQ(net.delay[late][rise][rise], expected.delay);
    EXPECT_EQ(net.slew[late][rise][rise], expected.slew);
    // The other nets have none, and neither has a port with a given transition.
    EXPECT_EQ(currents->wave(f.vertex("u2/Z", *currents), late, rise), nullptr);
    f.wire("in", "in", "u1/A", 3, 2000, 18);
    const auto port = f.calc();
    ASSERT_TRUE(port);
    EXPECT_EQ(port->wave(f.vertex("in", *port), late, rise), nullptr);
}

// What a receiver takes before the output passes its threshold sets the delay;
// after it, the rest of the transition.
TEST(CurrentSourceDesign, ReceiversTakeTheirTables)
{
    const double pin = 2 * ff, slew = 0.06 * ns; // INV_X1's; the inputs' transition as the tables measure it
    const auto delay = [&](double load) { return (0.023 + 0.21 * slew / ns + 2.1 * load / pf) * ns; };
    const auto transition = [&](double load) { return (0.012 + 0.105 * slew / ns + 4.2 * load / pf) * ns; };
    const auto time = [&](const sta::test::CurrentLibrary &options, const std::vector<const char *> &commands = {})
    {
        CurrentTiming f(options);
        EXPECT_TRUE(f.run("set_input_transition 0.08 [all_inputs]"));
        for (const char *command : commands)
            EXPECT_TRUE(f.run(command)) << command;
        const auto dc = f.calc();
        const EdgeTiming &e = f.edge("u1/A", "u1/Z", *dc);
        return std::pair(e.delay[late][fall][rise], e.slew[late][fall][rise] * 0.6);
    };
    const sta::test::CurrentLibrary equal{.receivers = true, .before = 1, .after = 1, .by_slew = 0};
    near_rel(time(equal).first, delay(pin), 1e-3);
    near_rel(time(equal).second, transition(pin), 1e-3);
    // Another capacitance altogether.
    const sta::test::CurrentLibrary three{.receivers = true, .before = 3, .after = 3, .by_slew = 0};
    near_rel(time(three).first, delay(3 * pin), 1e-3);
    near_rel(time(three).second, transition(3 * pin), 1e-3);
    // By its own input's transition: that of u1's output with the pin's capacitance.
    const sta::test::CurrentLibrary sloped{.receivers = true, .before = 1, .after = 1, .by_slew = 0.05};
    near_rel(time(sloped).first, delay(pin + 0.05 * pf / ns * transition(pin)), 1e-3);
    // One until the threshold and another after it.
    const sta::test::CurrentLibrary grows{.receivers = true, .before = 1, .after = 3, .by_slew = 0};
    near_rel(time(grows).first, delay(pin), 1e-3);
    EXPECT_GT(time(grows).second, 1.05 * transition(pin));
    // An arc's own by what the receiver drives: u2 has u3's 4 fF. INV's arcs come before the pin's.
    const sta::test::CurrentLibrary by_load{.receivers = true, .before = 1, .after = 1, .by_slew = 0, .arcs_of = "INV", .by_load = 0.5};
    near_rel(time(by_load).first, delay(pin + 0.5 * 4 * ff), 1e-3);
    // The net's capacitance is given with its pins': the receivers' is in it.
    const std::vector<const char *> given{"set_load -subtract_pin_load 0.02 [get_nets n1]"};
    near_rel(time(three, given).first, delay(20 * ff), 1e-3);
    const std::vector<const char *> wire_only{"set_load 0.02 [get_nets n1]"};
    near_rel(time(three, wire_only).first, delay(20 * ff + 3 * pin), 1e-3);
}

// Behind a wire as well: like the network with that capacitance at its far end.
TEST(CurrentSourceDesign, ReceiversBehindAWire)
{
    const auto time = [](double times, double far)
    {
        CurrentTiming f({.curved = true, .receivers = true, .before = times, .after = times, .by_slew = 0});
        f.wire("n1", "u1/Z", "u2/A", 3, 2000, far);
        const auto dc = f.calc();
        const EdgeTiming &e = f.edge("u1/A", "u1/Z", *dc);
        return std::pair(e.delay[late][fall][rise], e.slew[late][fall][rise]);
    };
    // INV_X1's pin has 2 fF.
    const auto base = time(1, 18), got = time(1.5, 18), exact = time(1, 19);
    EXPECT_NEAR(got.first, exact.first, 0.08 * (exact.first - base.first));
    EXPECT_NEAR(got.second, exact.second, 0.05 * (exact.second - base.second));
}

// Cells without currents are timed by their tables, counted and named.
TEST(CurrentSourceDesign, WithoutCurrents)
{
    CurrentTiming f({.given = [](const std::string &cell, const std::string &) { return cell != "INV_X2"; }});
    const auto tables = f.tables(), currents = f.calc();
    ASSERT_TRUE(tables && currents);
    EXPECT_EQ(currents->stats().current_edges, 3u);
    EXPECT_EQ(currents->stats().table_edges, 1u);
    for (const auto &[from, to] : chain_arcs)
        EXPECT_EQ(currents->lacks_currents(f.edge_id(from, to, *currents)), std::string_view(from) == "u3/A") << from;
    EXPECT_FALSE(tables->lacks_currents(f.edge_id("u3/A", "u3/Z", *tables)));
    EXPECT_LT(difference(f, *tables, *currents), 0.002);
    EXPECT_EQ(f.reported("STA-DLY-010"), 1u);
    // None at all.
    RcTiming g;
    const auto before = g.calc();
    g.option("delay_calc_model", "ccs");
    const auto after = g.calc();
    ASSERT_TRUE(before && after);
    EXPECT_EQ(after->stats().table_edges, 4u);
    for (const auto &[from, to] : chain_arcs)
        for (int mm : {early, late})
            EXPECT_EQ(g.edge(from, to, *before).delay[mm][rise][fall], g.edge(from, to, *after).delay[mm][rise][fall]);
}

// Nobody has to ask for currents: a library that has them is enough, for the cells that do.
TEST(CurrentSourceDesign, UsedOnceRead)
{
    CurrentTiming f({.given = [](const std::string &cell, const std::string &) { return cell != "INV_X2"; }});
    f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    const auto asked = f.calc();
    const auto warned = f.reported("STA-DLY-010"), told = f.reported("STA-DLY-011");
    EXPECT_EQ(warned, 1u);
    EXPECT_EQ(told, 1u);
    f.option("delay_calc_model", "auto");
    const auto automatic = f.calc();
    ASSERT_TRUE(asked && automatic);
    EXPECT_TRUE(automatic->options().currents);
    EXPECT_EQ(automatic->stats().current_edges, 3u);
    EXPECT_EQ(automatic->stats().table_edges, 1u);
    EXPECT_EQ(difference(f, *asked, *automatic), 0);
    // Cells without them are no surprise then.
    EXPECT_EQ(f.reported("STA-DLY-010"), warned);
    EXPECT_EQ(f.reported("STA-DLY-011"), told + 1);
    // The tables are there for who wants them.
    f.option("delay_calc_model", "nldm");
    const auto tables = f.calc();
    ASSERT_TRUE(tables);
    EXPECT_FALSE(tables->options().currents);
    EXPECT_GT(difference(f, *asked, *tables), 0);
    EXPECT_EQ(f.reported("STA-DLY-011"), told + 1);

    // It is the default.
    RcTiming unset("chain", {}, {sta::test::with_currents(sta::test::standard_library(), {})});
    const auto of_default = unset.calc();
    ASSERT_TRUE(of_default);
    EXPECT_EQ(of_default->stats().current_edges, 4u);

    // Libraries without any: the tables, and nothing is said.
    RcTiming g;
    const auto plain = g.calc();
    ASSERT_TRUE(plain);
    EXPECT_FALSE(plain->options().currents);
    EXPECT_EQ(g.reported("STA-DLY-010") + g.reported("STA-DLY-011"), 0u);
}

// A cell with currents in one of a corner's libraries and without in another is an error, unless
// the two are for other conditions.
TEST(CurrentSourceDesign, OneModelOfEachCell)
{
    const auto replaced = [](std::string text, const std::string &from, const std::string &to)
    {
        EXPECT_NE(text.find(from), std::string::npos) << from;
        return text.replace(text.find(from), from.size(), to);
    };
    const std::string currents = replaced(sta::test::with_currents(sta::test::standard_library(), {}), "library (sta_tt_0p9v)", "library (sta_tt_0p9v_ccs)");
    const std::string hot = replaced(replaced(currents, "sta_tt_0p9v_ccs", "sta_tt_0p9v_hot"), "nom_temperature : 25;", "nom_temperature : 125;");
    const std::string twin = replaced(sta::test::standard_library(), "library (sta_tt_0p9v)", "library (sta_tt_0p9v_twin)");
    RcTiming f("chain", {}, {sta::test::standard_library(), currents, hot, twin});
    const auto corner = [&] { return f.session.read().root().get_sta_scenario(f.scenario)->corner; }();
    const auto use = [&](le::StaCornerChanges changes)
    {
        le::ext::WriteView view = f.session.write("use");
        ASSERT_TRUE(view.update_sta_corner(corner, changes));
    };
    const auto refused = [&]
    {
        const auto delays = f.try_calc();
        return delays ? "" : delays.error().id + " " + delays.error().text;
    };
    using Names = std::vector<std::string>;
    // All of them, and the two in either order, whichever model is asked for.
    EXPECT_TRUE(refused().starts_with("STA-DLY-012 ")) << refused();
    for (const char *model : {"auto", "ccs", "nldm"})
        for (const Names &names : {Names{"sta_tt_0p9v", "sta_tt_0p9v_ccs"}, Names{"sta_tt_0p9v_ccs", "sta_tt_0p9v"}})
        {
            f.option("delay_calc_model", model);
            use({.library_names = names});
            const std::string text = refused();
            EXPECT_TRUE(text.starts_with("STA-DLY-012 ") && text.contains("cell INV_X1 ") && text.contains("sta_tt_0p9v (NLDM)") && text.contains("sta_tt_0p9v_ccs (CCS)")) << text;
        }
    f.option("delay_calc_model", "auto");
    // Early only.
    use({.library_names = Names{"sta_tt_0p9v"}, .early_library_names = Names{"sta_tt_0p9v", "sta_tt_0p9v_ccs"}});
    EXPECT_TRUE(refused().starts_with("STA-DLY-012 ")) << refused();
    // One for early and the other for late are two choices, not a mix.
    use({.early_library_names = Names{"sta_tt_0p9v_ccs"}});
    EXPECT_EQ(refused(), "");
    use({.early_library_names = Names{}});
    EXPECT_EQ(refused(), "");
    EXPECT_EQ(f.calc()->stats().current_edges, 0u);
    // For another temperature, or without another model: the first counts.
    use({.library_names = Names{"sta_tt_0p9v", "sta_tt_0p9v_hot", "sta_tt_0p9v_twin"}});
    EXPECT_EQ(refused(), "");
    EXPECT_EQ(f.calc()->stats().current_edges, 0u);
    use({.library_names = Names{"sta_tt_0p9v_hot", "sta_tt_0p9v"}});
    EXPECT_EQ(refused(), "");
    EXPECT_EQ(f.calc()->stats().current_edges, 4u);
}

// Only cells the design has matter, and a resize can bring one in.
TEST(CurrentSourceDesign, OneModelOfTheDesignsCells)
{
    // A macro's library with a copy of one cell, without currents.
    std::string copy = sta::test::standard_library();
    copy.replace(copy.find("library (sta_tt_0p9v)"), 21, "library (macros)");
    for (std::size_t at = 0; (at = copy.find("  cell (", at)) != std::string::npos; at += 8)
        if (copy.compare(at, 16, "  cell (INV_X2) ") != 0)
            copy.insert(at + 8, "M_");
    RcTiming f("chain", "module chain (in, out);\n  input in;\n  output out;\n  INV_X1 u1 (.A(in), .Z(out));\nendmodule\n", {sta::test::with_currents(sta::test::standard_library(), {}), copy});
    ASSERT_TRUE(f.calc());
    EXPECT_EQ(f.calc()->stats().current_edges, 1u);
    f.swap("u1", "INV_X2");
    const auto delays = f.try_calc();
    ASSERT_FALSE(delays);
    EXPECT_TRUE(delays.error().id == "STA-DLY-012" && delays.error().text.contains("cell INV_X2 ")) << delays.error().text;
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_TRUE(f.try_calc());
}

// One library with both currents and variation: its cells use both together. One with the same
// cells and only one of them beside it is an error.
TEST(CurrentSourceDesign, LibraryWithCurrentsAndVariation)
{
    const std::string both = sta::test::with_currents(varied_library(), {}), standard = "library (sta_tt_0p9v)";
    const auto named = [&](std::string text, const std::string &name) { return text.replace(text.find(standard), standard.size(), "library (" + name + ")"); };
    RcTiming f("chain", {}, {both, named(sta::test::with_currents(sta::test::standard_library(), {}), "only_ccs"), named(varied_library(), "only_lvf")});
    f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    const auto use = [&](std::vector<std::string> names)
    {
        le::ext::WriteView view = f.session.write("use");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::move(names)}));
    };
    use({"sta_tt_0p9v"});
    const auto delays = f.calc();
    ASSERT_TRUE(delays);
    EXPECT_EQ(delays->stats().current_edges, 4u);
    EXPECT_EQ(delays->stats().table_edges, 0u);
    EXPECT_EQ(delays->stats().varied_edges, 4u);
    EXPECT_EQ(delays->stats().unvaried_edges, 0u);
    use({"only_ccs"});
    const auto currents = f.calc();
    use({"only_lvf"});
    const auto varied = f.calc();
    ASSERT_TRUE(currents && varied);
    for (int out : {rise, fall})
    {
        const auto delay = [&](const DelayCalc &d) { return f.edge("u1/A", "u1/Z", d).delay[late][1 - out][out]; };
        const auto sigma = [&](const DelayCalc &d) { return d.sigma(f.edge_id("u1/A", "u1/Z", d), late, 1 - out, out); };
        EXPECT_EQ(delay(*delays), delay(*currents));
        EXPECT_NE(delay(*delays), delay(*varied));
        EXPECT_GT(sigma(*delays), 0);
        EXPECT_EQ(sigma(*currents), 0);
        // The library's table (its formula is in its comments), for no more than the whole load.
        const auto z = f.vertex("u1/Z", *delays);
        const double slew = 0.6 * delays->slew(f.vertex("u1/A", *delays), late, 1 - out), load = delays->load(z, late, out);
        const double whole = out == rise ? 0.00115 * ns + 0.0105 * slew + 0.105 * ns / pf * load : 0.00126 * ns + 0.0096 * slew + 0.102 * ns / pf * load;
        EXPECT_LE(sigma(*delays), whole * (1 + 1e-9));
        EXPECT_GE(sigma(*delays), sigma(*varied));
    }
    for (const auto &[other, models] : {std::pair{"only_ccs", "only_ccs (CCS)"}, std::pair{"only_lvf", "only_lvf (LVF)"}})
        for (const bool first : {false, true})
        {
            use(first ? std::vector<std::string>{other, "sta_tt_0p9v"} : std::vector<std::string>{"sta_tt_0p9v", other});
            const auto refused = f.try_calc();
            ASSERT_FALSE(refused) << other;
            EXPECT_TRUE(refused.error().id == "STA-DLY-012" && refused.error().text.contains("sta_tt_0p9v (CCS and LVF)") && refused.error().text.contains(models)) << refused.error().text;
        }
}

// One corner with cells whose library has variation (LVF) and a memory whose library has currents
// (CCS): each is timed by what its own library has.
TEST(CurrentSourceDesign, MemoryWithCurrentsAmongCellsWithVariation)
{
    const std::string cells = varied_library(), standard = "library (sta_tt_0p9v)";
    std::string memories = sta::test::with_currents(sta::test::standard_library(), {.receivers = true, .before = 1.5, .after = 2});
    memories.replace(memories.find(standard), standard.size(), "library (memories)");
    for (std::size_t at = 0; (at = memories.find("  cell (", at)) != std::string::npos; at += 8)
        memories.insert(at + 8, "M_");
    RcTiming f("mix", R"(
module M_DFF_X1 (D, CK, Q);
  input D, CK;
  output Q;
endmodule
module mix (clk, d, q);
  input clk, d;
  output q;
  wire a, b, c, e;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  INV_X1 g (.A(a), .Z(b));
  M_DFF_X1 m (.D(b), .CK(clk), .Q(c));
  INV_X1 h (.A(c), .Z(e));
  DFF_X1 r2 (.D(e), .CK(clk), .Q(q));
endmodule
)",
               {cells, memories});
    ASSERT_TRUE(f.run("create_clock -name clk -period 1 [get_ports clk]"));
    f.wire("b", "g/Z", "m/D", 2, 1500, 5);
    f.wire("c", "m/Q", "h/A", 2, 1500, 25);
    f.option("statistical_transitions", "false");
    const std::pair<const char *, const char *> of_cells[] = {{"r1/CK", "r1/Q"}, {"g/A", "g/Z"}, {"h/A", "h/Z"}};
    const auto sigma = [&](const char *from, const char *to, const DelayCalc &d, int out) { return d.sigma(f.edge_id(from, to, d), late, std::string_view(from).ends_with("CK") ? rise : 1 - out, out); };
    const auto delay = [&](const char *from, const char *to, const DelayCalc &d, int out) { return f.edge(from, to, d).delay[late][std::string_view(from).ends_with("CK") ? rise : 1 - out][out]; };
    const auto worst = [&](const char *to)
    {
        const le::ext::ReadView view = f.session.read();
        const auto slacks = f.engine->slacks(view, f.scenario);
        EXPECT_TRUE(slacks) << (slacks ? "" : slacks.error().text);
        sta::search::Check out;
        double least = std::numeric_limits<double>::infinity();
        if (slacks)
            for (const sta::search::TimingPath &p : sta::search::find_paths(**slacks, {.max_paths = 1000}))
                if (p.check.endpoint == (*slacks)->arrivals().graph().vertex(f.netlist->find_pin(to), false) && p.check.mm == late && p.slack() < least)
                {
                    out = p.check;
                    least = p.slack();
                }
        EXPECT_LT(least, 1) << to;
        return out;
    };

    // Both turn on by themselves, for their own cells.
    const auto both = f.calc();
    ASSERT_TRUE(both);
    EXPECT_EQ(both->stats().current_edges, 1u);
    EXPECT_EQ(both->stats().varied_edges, 4u);
    EXPECT_EQ(both->stats().unvaried_edges, 1u);
    for (const char *id : {"STA-DLY-011", "STA-VAR-012", "STA-VAR-002"})
        EXPECT_EQ(f.reported(id), 1u) << id;
    f.option("delay_calc_model", "nldm");
    const auto tables = f.calc();
    f.option("delay_calc_model", "auto");
    f.option("statistical_timing", "off");
    const auto exact = f.calc();
    f.option("statistical_timing", "auto");
    for (int out : {rise, fall})
    {
        for (const auto &[from, to] : of_cells)
        {
            EXPECT_GT(sigma(from, to, *both, out), 0) << from;
            EXPECT_EQ(sigma(from, to, *exact, out), 0) << from;
        }
        // A cell that drives the memory is timed by its tables, into the memory's plain pin capacitance.
        EXPECT_EQ(delay("g/A", "g/Z", *both, out), delay("g/A", "g/Z", *tables, out));
        // The memory by its currents, whatever varies around it; exactly, as nothing says how it varies.
        EXPECT_GT(std::abs(delay("m/CK", "m/Q", *both, out) / delay("m/CK", "m/Q", *tables, out) - 1), 0.005);
        EXPECT_EQ(delay("m/CK", "m/Q", *both, out), delay("m/CK", "m/Q", *exact, out));
        EXPECT_EQ(sigma("m/CK", "m/Q", *both, out), 0);
    }
    const auto to_memory = worst("m/D"), from_memory = worst("r2/D");
    EXPECT_EQ(to_memory.value_spread.variance, 0);
    EXPECT_GT(to_memory.arrival_spread.variance, 0);
    EXPECT_GT(from_memory.value_spread.variance, 0);
    EXPECT_EQ(f.reported("STA-VAR-013"), 1u);

    // A ratio for every cell is only for those without tables: the memory's.
    {
        le::ext::WriteView view = f.session.write("ratio");
        ASSERT_TRUE(view.create_sta_cell_variation({.corner = view.root().get_sta_scenario(f.scenario)->corner, .early_late = le::StaEarlyLate::BOTH, .rf = le::StaRiseFall::BOTH, .ratio = 0.05}));
    }
    const auto given = f.calc();
    EXPECT_EQ(given->stats().unvaried_edges, 0u);
    for (int out : {rise, fall})
    {
        near_rel(sigma("m/CK", "m/Q", *given, out), 0.05 * delay("m/CK", "m/Q", *both, out), 1e-12);
        for (const auto &[from, to] : of_cells)
            EXPECT_EQ(sigma(from, to, *given, out), sigma(from, to, *both, out)) << from;
    }
    EXPECT_LT(worst("r2/D").slack(), from_memory.slack());
    // Its setup time has no ratio: a derate allows for it.
    EXPECT_EQ(worst("m/D").slack(), to_memory.slack());
    ASSERT_TRUE(f.run("set_timing_derate -late -cell_check 1.1 [get_cells m]"));
    near_rel(worst("m/D").slack(), to_memory.slack() - 0.1 * to_memory.value, 1e-9);

    // The memory's transition varies by the ratio too, and so does what comes after it.
    f.option("statistical_transitions", "true");
    const auto carried = f.calc();
    for (int out : {rise, fall})
    {
        near_rel(sigma("m/CK", "m/Q", *carried, out), sigma("m/CK", "m/Q", *given, out), 1e-12);
        EXPECT_GT(carried->sigma(f.edge_id("m/Q", "h/A", *carried), late, out, out), 0);
        EXPECT_GT(sigma("h/A", "h/Z", *carried, out), 1.01 * sigma("h/A", "h/Z", *given, out));
    }
}

// The currents are read from the libraries once: another library's count from then on.
TEST(CurrentSourceDesign, FollowsTheLibrarysCurrents)
{
    CurrentTiming f;
    const auto delay = [&] { return f.edge("u1/A", "u1/Z", *f.calc()).delay[late][fall][rise]; };
    const double before = delay();
    {
        le::ext::WriteView view = f.session.write("library");
        std::vector<le::LibertyTableId> tables;
        view.root().for_each_liberty_table_id(
            [&](le::LibertyTableId id)
            {
                if (view.root().get_liberty_table(id)->kind == Kind::OUTPUT_CURRENT_RISE)
                    tables.push_back(id);
            });
        ASSERT_FALSE(tables.empty());
        for (const le::LibertyTableId id : tables)
        {
            std::vector<double> times(view.root().get_liberty_table(id)->times.begin(), view.root().get_liberty_table(id)->times.end());
            for (double &t : times)
                t += 10 * ps;
            ASSERT_TRUE(view.update_liberty_table(id, {.times = le::SharedArray<double>(times)}));
        }
    }
    near_rel(delay(), before + 10 * ps, 1e-3);
}

// Whether there are any is seen again when a library is read, with no option set.
TEST(CurrentSourceDesign, FollowsTheLibrariesRead)
{
    RcTiming f;
    const auto read = [&](const std::string &text)
    {
        const auto path = std::filesystem::temp_directory_path() / std::format("sta_currents_read_{}.lib", getpid());
        std::ofstream(path) << text;
        const std::vector<std::string> files{path.string()};
        le::ext::WriteView view = f.session.write("read");
        ASSERT_TRUE(le::liberty::load_libraries(view, le::liberty::build_files(files), files));
        std::filesystem::remove(path);
    };
    const auto count = [&]
    {
        const auto delays = f.calc();
        return delays ? delays->stats().current_edges : 0;
    };
    EXPECT_EQ(count(), 0u);
    read(sta::test::with_currents(sta::test::standard_library(), {}));
    EXPECT_EQ(count(), 4u);
    read(sta::test::standard_library());
    EXPECT_EQ(count(), 0u);
    // A library with currents beside it is an error, until it is for another temperature.
    std::string other = sta::test::with_currents(sta::test::standard_library(), {});
    const std::string name = "library (sta_tt_0p9v)";
    ASSERT_NE(other.find(name), std::string::npos);
    read(other.replace(other.find(name), name.size(), "library (sta_other)"));
    const auto refused = f.try_calc();
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().id, "STA-DLY-012");
    {
        le::ext::WriteView view = f.session.write("hot");
        for (const le::LibertyLibraryId id : view.root().get_liberty_library_ids())
            if (view.root().get_liberty_library(id)->name == "sta_other")
            {
                ASSERT_TRUE(view.update_liberty_library(id, {.nom_temperature = 125}));
            }
    }
    EXPECT_TRUE(f.try_calc());
}

TEST(CurrentSourceDesign, ReportShowsTheCalculation)
{
    CurrentTiming f({.receivers = true, .before = 1.5, .after = 0.5, .by_slew = 0, .given = [](const std::string &cell, const std::string &) { return cell != "INV_X2"; }});
    f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    const auto dc = f.calc();
    ASSERT_TRUE(dc);
    const auto report = [&](std::string_view from, std::string_view to)
    {
        const auto text = sta::report::delay_calculation(*dc, f.netlist->find_pin(from), f.netlist->find_pin(to), {.min_max = late, .units = {}, .digits = 6});
        EXPECT_TRUE(text);
        return text.value_or("");
    };
    const std::string cell = report("u1/A", "u1/Z");
    for (const std::string &text : {std::string("Receivers beyond their pins' capacitances: 0.001000 pF until the output passes its delay threshold, -0.001000 pF after it"),
                                    std::string("From the library's output currents: until the threshold as into 0.0"),
                                    std::format("    Delay: {:.6f} ns", f.edge("u1/A", "u1/Z", *dc).delay[late][fall][rise] / ns)})
        EXPECT_TRUE(cell.contains(text)) << text << "\nin\n" << cell;
    EXPECT_FALSE(cell.contains(" table "));
    EXPECT_TRUE(report("u1/Z", "u2/A").contains("Driven by the waveform of the driver's output currents"));
    const std::string other = report("u3/A", "u3/Z");
    EXPECT_TRUE(other.contains("The library has no output currents for this: its delay tables are used") && other.contains("Delay table cell_rise")) << other;
}

// A real library: Nangate45's currents against its own tables on AES_1 (ISPD22), without
// wires and with some, and what they cost (STA_BENCH_DATA, not in CI).
TEST(CurrentSourceDesign, BenchNangate45)
{
    const char *data = std::getenv("STA_BENCH_DATA");
    if (!data)
        GTEST_SKIP() << "STA_BENCH_DATA not set";
    const std::filesystem::path root(data);
    const auto lib = root / "__Nangate" / "NangateOpenCellLibrary_typical_ccs.lib", verilog = root / "AES_1" / "design_original.v";
    if (!std::filesystem::exists(lib) || !std::filesystem::exists(verilog))
        GTEST_SKIP() << "AES_1 or Nangate45 not found";

    le::ext::register_all();
    le::Session session;
    le::ext::ExtensionContext ctx{session.handle(), "sta"};
    const std::shared_ptr<sta::Engine> engine = sta::engine(ctx);
    const auto stubs = std::filesystem::temp_directory_path() / std::format("sta_current_bench_{}.v", getpid());
    std::shared_ptr<const le::liberty::CompiledLibraries> libraries;
    le::StaScenarioId scenario;
    le::RcCornerId corner;
    le::DesignId top;
    {
        le::ext::WriteView view = session.write("setup");
        ASSERT_TRUE(le::liberty::load_libraries(view, le::liberty::build_files({lib.string()}), {lib.string()}));
        libraries = le::liberty::CompiledLibraries::compile(view.root(), nullptr, true);
        std::ofstream out(stubs);
        for (const auto &cell : libraries->libraries()[0]->cells())
        {
            std::string body, list;
            for (const auto &pin : cell.pins)
            {
                list += (list.empty() ? "" : ", ") + pin.name;
                body += std::format("  {} {};\n", pin.direction == le::LibertyPinDirection::OUTPUT ? "output" : "input", pin.name);
            }
            out << std::format("module {} ({});\n{}endmodule\n", cell.name, list, body);
        }
        out.close();
        ASSERT_TRUE(view.read_verilog(std::vector<std::string>{stubs.string(), verilog.string()}, true, "d_aes"));
        (void)view.link_unresolved_instances();
        top = view.root().get_design_by_name(view.root().get_library_by_name("d_aes"), "aes");
        ASSERT_TRUE(view.set_current_schematic(view.root().get_design_schematic(top)));
        scenario = (*sta::model::ensure_scenarios(view)).front();
        corner = *view.create_rc_corner({.name = "typ"});
    }
    std::filesystem::remove(stubs);
    const auto run = [&](const char *model)
    {
        {
            le::ext::WriteView view = session.write("option");
            EXPECT_TRUE(sta::model::set_option(view, "delay_calc_model", model));
        }
        double best = 1e9;
        std::shared_ptr<const DelayCalc> out;
        for (int i = 0; i < 4; ++i) // the first links, and reads the currents
        {
            sta::Engine fresh(ctx);
            const le::ext::ReadView view = session.read();
            sta::Engine &use = i == 0 ? *engine : fresh;
            EXPECT_TRUE(use.graph(view));
            const auto start = std::chrono::steady_clock::now();
            const auto got = use.delay_calc(view, scenario);
            EXPECT_TRUE(got) << (got ? "" : got.error().text);
            best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
            if (got)
                out = *got;
        }
        std::cout << model << ": " << 1000 * best << " ms, " << out->stats().edges << " edges, " << out->stats().current_edges << " by currents, " << out->stats().table_edges
                  << " by tables, " << out->stats().unsettled_edges << " unsettled\n";
        return out;
    };
    const auto compare = [&](const char *what)
    {
        const auto tables = run("nldm"), currents = run("ccs");
        std::vector<double> delay, slew;
        const auto &graph = tables->graph();
        for (sta::graph::EdgeId e = 0; e < graph.edges().size(); ++e)
            if (graph.edges()[e].kind == sta::graph::EdgeKind::cell)
                for (int i : {rise, fall})
                    for (int o : {rise, fall})
                        if (const EdgeTiming &a = tables->edge(e), &b = currents->edge(e); a.has(late, i, o) && b.has(late, i, o))
                        {
                            delay.push_back((b.delay[late][i][o] - a.delay[late][i][o]) / ps);
                            slew.push_back(b.slew[late][i][o] / a.slew[late][i][o]);
                        }
        for (auto *v : {&delay, &slew})
            std::ranges::sort(*v);
        const auto at = [](const std::vector<double> &v, double share) { return v[static_cast<std::size_t>(share * static_cast<double>(v.size() - 1))]; };
        std::cout << what << ": currents less tables, at 1, 10, 50, 90, 99 %:\n  delay (ps)";
        for (const double share : {0.01, 0.1, 0.5, 0.9, 0.99})
            std::cout << " " << at(delay, share);
        std::cout << "\n  transition (ratio)";
        for (const double share : {0.01, 0.1, 0.5, 0.9, 0.99})
            std::cout << " " << at(slew, share);
        std::cout << std::endl;
    };
    // At the library's own slews and loads its currents have to give what its tables say.
    {
        using K = le::LibertyTableKind;
        const auto currents = sta::delaycalc::CurrentTables::of(*libraries, nullptr);
        std::vector<double> delay, slew, receiver;
        const Thresholds th = Thresholds::of(libraries->libraries()[0].get());
        for (const auto &cell : libraries->libraries()[0]->cells())
        {
            for (const auto &arc : cell.arcs)
                for (int o : {rise, fall})
                {
                    const auto *d = arc.table(o == rise ? K::CELL_RISE : K::CELL_FALL), *t = arc.table(o == rise ? K::RISE_TRANSITION : K::FALL_TRANSITION);
                    const sta::delaycalc::CurrentTable *c = currents->find(arc, o);
                    if (!d || !t || !c || arc.timing_sense == le::LibertyTimingSense::NON_UNATE)
                        continue;
                    for (double in : d->axis(0))
                        for (double load : d->axis(1))
                        {
                            const int i = arc.timing_sense == le::LibertyTimingSense::NEGATIVE_UNATE ? 1 - o : o;
                            const auto x = sta::delaycalc::arc_delay(arc, th, i, o, th.to_canonical(in, i), {.c_near = load});
                            const auto y = sta::delaycalc::arc_delay(*c, th, i, o, th.to_canonical(in, i), {.c_near = load}, {.c_near = load}, nullptr);
                            delay.push_back((y.delay - x->delay) / ps);
                            slew.push_back(y.slew / x->slew);
                        }
                }
            for (const auto &arc : cell.arcs)
                for (const auto kind : {K::RECEIVER_CAPACITANCE1_RISE, K::RECEIVER_CAPACITANCE2_RISE})
                    if (const auto *table = arc.table(kind))
                        for (double in : table->axis(0))
                            for (double load : table->axis(1))
                                receiver.push_back(table->lookup({.input_transition = in, .output_load = load}) / cell.pins[arc.from_pin].rise_capacitance);
        }
        const auto at = [](std::vector<double> &v, double share)
        {
            std::ranges::sort(v);
            return v.at(static_cast<std::size_t>(share * static_cast<double>(v.size() - 1)));
        };
        std::cout << "receiver over pin capacitance, at 1, 50, 99 %: " << at(receiver, 0.01) << " " << at(receiver, 0.5) << " " << at(receiver, 0.99) << "\n";
        EXPECT_NEAR(at(delay, 0.5), 0, 0.1);
        EXPECT_GT(at(delay, 0.01), -2);
        EXPECT_LT(at(delay, 0.99), 4);
        EXPECT_NEAR(at(slew, 0.5), 1, 0.01);
        EXPECT_GT(at(slew, 0.01), 0.95);
        EXPECT_LT(at(slew, 0.99), 1.05);
    }
    // Here the two differ by the receivers' capacitances too, which this library has above its pins'.
    compare("without wires");
    {
        const auto netlist = *sta::netlist::FlatNetlist::link(session.read(), libraries, {.top = top});
        le::ext::WriteView view = session.write("extract");
        std::mt19937 random(3);
        for (Index k = 0; k < netlist->nets().size(); ++k)
        {
            const auto &pins = netlist->nets()[k].pins;
            if (pins.size() < 2 || pins.size() > 50)
                continue;
            le::ext::ParasiticsBuilder rc;
            std::vector<Index> order(pins.begin(), pins.end());
            std::ranges::stable_partition(order, [&](Index p) { return netlist->pins()[p].drives(); });
            std::uint32_t last = 0;
            for (std::size_t i = 0; i < order.size(); ++i)
            {
                const std::uint32_t node = rc.add_node();
                rc.add_capacitor(node, (0.5 + 0.01 * static_cast<double>(random() % 400)) * ff);
                if (i)
                    rc.add_resistor(last, node, 20 + static_cast<double>(random() % 600));
                last = node;
                if (netlist->pins()[order[i]].is_port())
                    rc.add_port(node, le::OccurrenceOf<le::PortId>{netlist->pins()[order[i]].port, {}});
                else
                    rc.add_pin(node, netlist->pin_occurrence(order[i]));
            }
            ASSERT_TRUE(rc.create(view, corner, netlist->net_occurrence(k), "mock"));
        }
    }
    compare("with wires");
}
