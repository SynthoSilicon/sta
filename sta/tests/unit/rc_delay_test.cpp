// Effective capacitance and RC wire delay (STA-051, plan §5.7.3-5.7.4): the
// numerics against closed forms, an exact transient solution and (when it
// is installed) ngspice, then whole nets through the engine. Library values
// come from the synthetic library's closed forms (a + b·slew + c·load, ns
// and pF).

#include "delaycalc/ceff.hpp"
#include "delaycalc/delay_calc.hpp"
#include "delaycalc/wire.hpp"
#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "report/delay_calculation.hpp"

#include "sdc_fixture.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace
{
    using namespace sta::delaycalc;
    using sta::netlist::Index;
    using sta::parasitics::PiModel;
    using sta::test::SdcFixture;

    constexpr double ns = 1e-9, pf = 1e-12, ff = 1e-15, ps = 1e-12;
    constexpr double span = 0.6; // the library's 20-80 slews
    constexpr double inv1_a = 2 * ff, inv2_a = 4 * ff;

    // INV_X1's tables (delay_calc_test.cpp).
    double inv1_rise(double slew, double load) { return (0.023 + 0.21 * slew / ns + 2.1 * load / pf) * ns; }
    double inv1_rise_t(double slew, double load) { return (0.012 + 0.105 * slew / ns + 4.2 * load / pf) * ns; }

    void near_rel(double actual, double expected, double rel = 1e-9) { EXPECT_NEAR(actual, expected, std::abs(expected) * rel + 1e-24); }

    // An RC tree driven at node 0: node i hangs off parent[i] < i.
    struct Tree
    {
        std::vector<std::uint32_t> parent{0};
        std::vector<double> ohms{0}, caps{0};
        std::uint32_t add(std::uint32_t from, double r, double c)
        {
            parent.push_back(from);
            ohms.push_back(r);
            caps.push_back(c);
            return static_cast<std::uint32_t>(parent.size() - 1);
        }
        std::uint32_t size() const { return static_cast<std::uint32_t>(parent.size()); }
        std::vector<std::uint32_t> leaves() const
        {
            std::vector<std::uint32_t> out;
            for (std::uint32_t k = 1; k < size(); ++k)
                if (std::ranges::find(parent.begin() + 1, parent.end(), k) == parent.end())
                    out.push_back(k);
            return out;
        }
        sta::parasitics::Moments moments() const
        {
            std::vector<std::uint32_t> a(parent.begin() + 1, parent.end()), b;
            for (std::uint32_t k = 1; k < size(); ++k)
                b.push_back(k);
            const std::vector<double> r(ohms.begin() + 1, ohms.end());
            return *sta::parasitics::moments(size(), {.a = a, .b = b, .ohms = r}, caps, 0);
        }
    };

    struct Measured
    {
        double delay = 0; // 50 % to 50 %
        double slew = 0;  // 20-80 %, as a full ramp
    };

    // The exact response to a ramp, by fine trapezoidal steps on the whole
    // network: no moments, so it shares nothing with what it checks.
    std::vector<Measured> transient(const Tree &t, double ramp)
    {
        const std::uint32_t n = t.size();
        double slowest = 0;
        for (std::uint32_t k = 1; k < n; ++k)
        {
            double r = 0;
            for (std::uint32_t at = k; at; at = t.parent[at])
                r += t.ohms[at];
            slowest += r * t.caps[k];
        }
        const double dt = std::min(ramp, slowest) / 2000;
        std::vector<double> g(n), c(n), diagonal(n), rhs(n), v(n), next(n), current(n);
        for (std::uint32_t k = 1; k < n; ++k)
        {
            g[k] = 1 / t.ohms[k];
            c[k] = 2 * t.caps[k] / dt;
            diagonal[k] = g[k] + c[k];
        }
        for (std::uint32_t k = 1; k < n; ++k)
            if (t.parent[k])
                diagonal[t.parent[k]] += g[k];
        for (std::uint32_t k = n; --k > 0;)
            if (t.parent[k])
                diagonal[t.parent[k]] -= g[k] * g[k] / diagonal[k];
        const double levels[] = {0.2, 0.5, 0.8};
        std::vector<std::array<double, 3>> at(n, {-1, -1, -1});
        for (double time = 0; std::ranges::any_of(at.begin() + 1, at.end(), [](const auto &a) { return a[2] < 0; }); time += dt)
        {
            next[0] = std::min(1.0, (time + dt) / ramp);
            for (std::uint32_t k = 1; k < n; ++k)
                rhs[k] = c[k] * v[k] + current[k];
            for (std::uint32_t k = n; --k > 0;)
                if (t.parent[k])
                    rhs[t.parent[k]] += rhs[k] * g[k] / diagonal[k];
            for (std::uint32_t k = 1; k < n; ++k)
                next[k] = (rhs[k] + g[k] * next[t.parent[k]]) / diagonal[k];
            for (std::uint32_t k = 1; k < n; ++k)
            {
                current[k] = c[k] * (next[k] - v[k]) - current[k];
                for (int i = 0; i < 3; ++i)
                    if (at[k][i] < 0 && next[k] >= levels[i])
                        at[k][i] = time + dt * (levels[i] - v[k]) / (next[k] - v[k]);
            }
            v = next;
        }
        std::vector<Measured> out(n);
        for (std::uint32_t k = 1; k < n; ++k)
            out[k] = {at[k][1] - ramp / 2, (at[k][2] - at[k][0]) / 0.6};
        return out;
    }

    Measured model(const sta::parasitics::Moments &m, std::uint32_t k, double ramp)
    {
        const WireTiming t = wire_timing(WireModel::of({m.m1[k], m.m2[k], m.m3[k]}), ramp, 0.5, {});
        return {t.delay, t.slew};
    }

    struct Case
    {
        Tree tree;
        double ramp;
    };

    // 20 networks: lines, stars, and random trees, with loads beside the
    // driver and at the far end, and ramps from faster to slower than the wire.
    std::vector<Case> networks()
    {
        std::vector<Case> out;
        std::mt19937 random(31);
        const auto between = [&](double a, double b) { return a + (b - a) * static_cast<double>(random()) / 4294967296.0; };
        for (int i = 0; i < 20; ++i)
        {
            Tree t;
            const int nodes = 4 + i;
            const double r = between(10, 150), c = between(0.5, 4) * ff;
            for (int k = 1; k <= nodes; ++k)
            {
                const std::uint32_t last = t.size() - 1;
                const std::uint32_t from = i % 3 == 0 ? last : i % 3 == 1 ? (k % 4 == 1 ? 0 : last) : between(0, 1) < 0.6 ? last : random() % t.size();
                t.add(from, r * between(0.5, 1.5), c * between(0.5, 1.5));
            }
            for (std::uint32_t leaf : t.leaves())
                t.caps[leaf] += between(1, 4) * ff;
            out.push_back({std::move(t), std::array{20.0, 60.0, 150.0}[static_cast<std::size_t>(i % 3 + i / 3) % 3] * ps});
        }
        return out;
    }
}

// All of the load without resistance, only the near capacitance behind an
// infinite one, and in between the charge of the ramp response.
TEST(EffectiveCapacitance, LimitsAndCharge)
{
    const double t = 50 * ps;
    near_rel(effective_capacitance({5 * ff, 0, 20 * ff}, t), 25 * ff);
    near_rel(effective_capacitance({5 * ff, 1e-6, 20 * ff}, t), 25 * ff, 1e-6);
    near_rel(effective_capacitance({5 * ff, 1e12, 20 * ff}, t), 5 * ff, 1e-6);
    near_rel(effective_capacitance({5 * ff, 1000, 20 * ff}, 0), 5 * ff);
    double last = 25 * ff;
    for (double r = 1; r < 1e7; r *= 3)
    {
        const double c = effective_capacitance({5 * ff, r, 20 * ff}, t);
        EXPECT_LT(c, last);
        EXPECT_GT(c, 5 * ff);
        last = c;
    }
    // c_far's own voltage is a one-pole ramp response: C2·v2 is its charge.
    const double tau = 1000 * 20 * ff;
    const double v2 = WireModel::elmore(tau).response(t, 4 * t), v = 0.25;
    near_rel(effective_capacitance({5 * ff, 1000, 20 * ff}, t), 5 * ff + 20 * ff * v2 / v);
}

// Through a cell's tables: the same limits, and a capacitance consistent
// with the transition it gives.
TEST(EffectiveCapacitance, CellArcs)
{
    SdcFixture f("chain");
    const liberty::CompiledLibrary *lib = f.libraries->library("sta_tt_0p9v");
    ASSERT_TRUE(lib);
    const Thresholds th = Thresholds::of(lib);
    const liberty::CompiledArc &arc = lib->cell("INV_X1")->arcs.front();
    const double in = 0.1 * ns;
    const auto at = [&](double r) { return *arc_delay(arc, th, fall, rise, in, PiModel{5 * ff, r, 40 * ff}); };
    const auto lumped = [&](double c) { return *arc_delay(arc, th, fall, rise, in, c); };

    near_rel(at(0).delay, lumped(45 * ff).delay);
    near_rel(at(0).slew, lumped(45 * ff).slew);
    EXPECT_EQ(at(0).iterations_delay, 0);
    near_rel(at(1e-3).delay, lumped(45 * ff).delay, 1e-6);
    near_rel(at(1e9).delay, lumped(5 * ff).delay, 1e-4);
    near_rel(at(1e9).slew, lumped(5 * ff).slew, 1e-4);

    const LoadedArcDelay mid = at(2000);
    EXPECT_TRUE(mid.converged);
    EXPECT_GT(mid.iterations_delay, 1);
    // The slew's charge is taken over longer (to 80 %) than the delay's (50 %).
    EXPECT_LT(mid.ceff_delay, mid.ceff_slew);
    EXPECT_LT(mid.ceff_slew, 45 * ff);
    near_rel(mid.ceff_delay, effective_capacitance({5 * ff, 2000, 40 * ff}, 0.5 * lumped(mid.ceff_delay).slew), 2e-3);
    near_rel(mid.ceff_slew, effective_capacitance({5 * ff, 2000, 40 * ff}, 0.8 * lumped(mid.ceff_slew).slew), 2e-3);
    near_rel(mid.delay, inv1_rise(0.06 * ns, mid.ceff_delay));
    near_rel(mid.slew, inv1_rise_t(0.06 * ns, mid.ceff_slew) / span);

    // The table's transition grows by 4.2 ns/pF: R·ln(0.8/0.2) between 20 and 80 %.
    near_rel(driver_resistance(arc, th, fall, rise, in, 20 * ff), 4200 / std::log(4.0), 1e-6);

    // Asymmetric thresholds: a falling output passes 30 % after 70 % of its
    // transition, so the delay's charge is taken over longer.
    Thresholds skewed = th;
    skewed.output[fall] = 0.3;
    skewed.derive();
    const PiModel pi{5 * ff, 2000, 40 * ff};
    EXPECT_GT(arc_delay(arc, skewed, rise, fall, in, pi)->ceff_delay, arc_delay(arc, th, rise, fall, in, pi)->ceff_delay);
}

// A wire about as resistive as its driver, where putting the charge back
// barely moves the capacitance: it still settles, at the right value.
TEST(EffectiveCapacitance, SettlesWithAResistiveWire)
{
    SdcFixture f("chain");
    const liberty::CompiledLibrary *lib = f.libraries->library("sta_tt_0p9v");
    ASSERT_TRUE(lib);
    const Thresholds th = Thresholds::of(lib);
    const liberty::CompiledArc &arc = lib->cell("INV_X1")->arcs.front();
    for (const double r : {1000.0, 1750.0, 3500.0, 7000.0})
        for (const double far : {20 * ff, 100 * ff, 1 * pf})
        {
            const PiModel pi{0.5 * ff, r, far};
            const auto at = arc_delay(arc, th, fall, rise, 0.01 * ns, pi);
            ASSERT_TRUE(at);
            EXPECT_TRUE(at->converged) << r << " " << far;
            for (const auto &[ceff, fraction] : {std::pair{at->ceff_delay, 0.5}, std::pair{at->ceff_slew, 0.8}})
            {
                // By bisection, from the closed form.
                double low = pi.c_near, high = pi.total();
                for (int i = 0; i < 60; ++i)
                {
                    const double mid = (low + high) / 2;
                    (effective_capacitance(pi, fraction * inv1_rise_t(0.006 * ns, mid) / span) > mid ? low : high) = mid;
                }
                near_rel(ceff, low, 1e-3);
            }
        }
}

// One pole: the ramp response's closed form (plan §5.7.4), and its crossings.
TEST(WireDelay, OnePoleMatchesTheFormula)
{
    for (const double tau : {1 * ps, 20 * ps, 300 * ps})
    {
        const double ramp = 50 * ps;
        const WireModel w = WireModel::elmore(tau);
        for (const double t : {5 * ps, 30 * ps, 49.9 * ps})
            near_rel(w.response(t, ramp), (t - tau * (1 - std::exp(-t / tau))) / ramp, 1e-9);
        for (const double t : {50.1 * ps, 80 * ps, 200 * ps})
            near_rel(w.response(t, ramp), 1 - tau / ramp * (std::exp(ramp / tau) - 1) * std::exp(-t / tau), 1e-9);
        for (const double x : {0.1, 0.5, 0.9, 0.999})
        {
            near_rel(w.response(w.crossing(x, ramp), ramp), x, 1e-8);
            // A step: -tau·ln(1 - x).
            near_rel(w.crossing(x, 0), -tau * std::log(1 - x), 1e-8);
        }
    }
    // No wire: the thresholds' shift along the ramp, and the ramp itself.
    const WireTiming none = wire_timing({}, 100 * ps, 0.5, {.delay = 0.4});
    near_rel(none.delay, -10 * ps);
    near_rel(none.slew, 100 * ps);
    // A negligible wire gives the same.
    const WireTiming tiny = wire_timing(WireModel::elmore(1e-6 * ps), 100 * ps, 0.5, {.delay = 0.4});
    EXPECT_NEAR(tiny.delay, -10 * ps, 1e-5 * ps);
    EXPECT_NEAR(tiny.slew, 100 * ps, 1e-5 * ps);
}

// Each fit matches the moments it uses; moments no RC network of that order
// has fall back to the next simpler fit.
TEST(WireDelay, FitsAndFallbacks)
{
    const auto moment = [](const WireModel &w, int order)
    { return w.k[0] * std::pow(w.tau[0], order) + w.k[1] * std::pow(w.tau[1], order); };

    // A two-section line's end: two poles exactly, as its zero is at infinity.
    Tree line;
    line.add(0, 100, 10 * ff);
    line.add(1, 100, 10 * ff);
    const auto m = line.moments();
    const WireModel end = WireModel::of({m.m1[2], m.m2[2], m.m3[2]});
    EXPECT_EQ(end.poles, 2);
    near_rel(moment(end, 1), m.m1[2]);
    near_rel(moment(end, 2), m.m2[2]);
    near_rel(moment(end, 3), m.m3[2], 1e-6);
    // Its middle has a zero, and m2 > m1², which two poles alone can't match.
    const WireModel middle = WireModel::of({m.m1[1], m.m2[1], m.m3[1]});
    EXPECT_GT(m.m2[1], m.m1[1] * m.m1[1]);
    EXPECT_EQ(middle.fit, WireFit::two_pole_zero);
    near_rel(moment(middle, 3), m.m3[1], 1e-6);

    // One RC is one pole.
    EXPECT_EQ(WireModel::of({10 * ps, 100 * ps * ps, 1000 * ps * ps * ps}).fit, WireFit::one_pole);
    // m3 impossible, m1 and m2 fine: two poles.
    const WireModel two = WireModel::of({10 * ps, 80 * ps * ps, 0});
    EXPECT_EQ(two.fit, WireFit::two_pole);
    near_rel(moment(two, 1), 10 * ps);
    near_rel(moment(two, 2), 80 * ps * ps);
    // Neither fits: complex poles, or m2 > m1² with a bad m3.
    for (const WireMoments bad : {WireMoments{10 * ps, 20 * ps * ps, 0}, WireMoments{10 * ps, 150 * ps * ps, 0}})
    {
        const WireModel one = WireModel::of(bad);
        EXPECT_EQ(one.fit, WireFit::one_pole);
        near_rel(one.tau[0], 10 * ps);
    }
    EXPECT_EQ(WireModel::of({}).fit, WireFit::none);

    // Whatever the fit, the response never leads the ramp, and once above 0
    // only rises.
    for (const Case &c : networks())
    {
        const auto all = c.tree.moments();
        for (std::uint32_t k = 1; k < c.tree.size(); ++k)
        {
            const WireModel w = WireModel::of({all.m1[k], all.m2[k], all.m3[k]});
            double last = 0;
            for (double t = 0; t < c.ramp + 20 * w.tau[0]; t += c.ramp / 20)
            {
                const double v = w.response(t, c.ramp);
                if (last > 0)
                    EXPECT_GE(v, last - 1e-12);
                EXPECT_LE(v, std::min(1.0, t / c.ramp) + 1e-12);
                last = v;
            }
        }
    }
}

// The far end of a line, where the fit's zero is negative: the response dips
// below 0 at first, and every fraction is still crossed once, where the exact
// response crosses it.
TEST(WireDelay, FarEndOfALine)
{
    Tree line;
    for (std::uint32_t k = 0; k < 20; ++k)
        line.add(k, 100, 2 * ff);
    const auto m = line.moments();
    const WireModel w = WireModel::of({m.m1[20], m.m2[20], m.m3[20]});
    EXPECT_EQ(w.fit, WireFit::two_pole_zero);
    EXPECT_GT(w.k[0], 1);
    const double ramp = 5 * ps;
    EXPECT_LT(w.response(ramp / 2, ramp), 0);
    double last = 0;
    for (const double x : {0.001, 0.1, 0.5, 0.9, 0.999})
    {
        const double t = w.crossing(x, ramp);
        near_rel(w.response(t, ramp), x, 1e-8);
        EXPECT_GT(t, last);
        last = t;
    }
    const auto exact = transient(line, ramp);
    const Measured got = model(m, 20, ramp);
    near_rel(got.delay, exact[20].delay, 0.02);
    near_rel(got.slew, exact[20].slew, 0.02);
}

// Every load of 20 networks, within 2 % of the exact transient.
TEST(WireDelay, MatchesTheExactTransient)
{
    int number = 0;
    for (const Case &c : networks())
    {
        SCOPED_TRACE(number++);
        const auto m = c.tree.moments();
        const auto exact = transient(c.tree, c.ramp);
        for (std::uint32_t k : c.tree.leaves())
        {
            const Measured got = model(m, k, c.ramp);
            near_rel(got.delay, exact[k].delay, 0.02);
            near_rel(got.slew, exact[k].slew, 0.02);
        }
    }
}

// The same networks in ngspice, driven by a PWL ramp.
TEST(WireDelay, MatchesNgspice)
{
    if (std::system("command -v ngspice >/dev/null 2>&1") != 0)
        GTEST_SKIP() << "ngspice isn't installed";
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / std::format("sta_rc_delay_{}", ::getpid());
    std::filesystem::create_directories(dir);
    int number = 0;
    for (const Case &c : networks())
    {
        SCOPED_TRACE(number++);
        const auto m = c.tree.moments();
        const auto leaves = c.tree.leaves();
        const double stop = c.ramp + 12 * *std::ranges::max_element(m.m1), step = std::min(c.ramp, stop) / 2000;
        {
            std::ofstream deck(dir / "deck.sp");
            deck << std::format("* an RC tree driven by a ramp\nVin n0 0 PWL(0 0 {:g} 1)\n", c.ramp);
            for (std::uint32_t k = 1; k < c.tree.size(); ++k)
                deck << std::format("R{0} n{1} n{0} {2:.9g}\nC{0} n{0} 0 {3:.9g}\n", k, c.tree.parent[k], c.tree.ohms[k], c.tree.caps[k]);
            deck << std::format(".options reltol=1e-6\n.tran {:g} {:g} 0 {:g}\n", step, stop, step);
            for (std::uint32_t k : leaves)
                for (const auto &[name, level] : {std::pair{"lo", 0.2}, std::pair{"mid", 0.5}, std::pair{"hi", 0.8}})
                    deck << std::format(".measure tran {}{} when v(n{})={}\n", name, k, k, level);
            deck << ".end\n";
        }
        ASSERT_EQ(std::system(std::format("ngspice -b '{0}/deck.sp' > '{0}/out.txt' 2>&1", dir.string()).c_str()), 0);
        std::map<std::string, double> measured;
        std::ifstream out(dir / "out.txt");
        for (std::string line; std::getline(out, line);)
            if (const auto equals = line.find('='); equals != std::string::npos)
                measured[line.substr(0, line.find_first_of(" ="))] = std::strtod(line.c_str() + equals + 1, nullptr);
        for (std::uint32_t k : leaves)
        {
            const std::string id = std::to_string(k);
            ASSERT_TRUE(measured.contains("lo" + id) && measured.contains("mid" + id) && measured.contains("hi" + id));
            const Measured got = model(m, k, c.ramp);
            near_rel(got.delay, measured["mid" + id] - c.ramp / 2, 0.02);
            near_rel(got.slew, (measured["hi" + id] - measured["lo" + id]) / 0.6, 0.02);
        }
    }
    std::filesystem::remove_all(dir);
}

namespace
{
    // The chain design in -> u1 -> n1 -> u2 -> n2 -> u3 (INV_X2) -> n3 -> u4
    // -> out, with RC written like an extractor would.
    struct RcTiming : SdcFixture
    {
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);
        le::StaScenarioId scenario;
        le::RcCornerId corner;
        le::NetParasiticsId n1_rc;

        explicit RcTiming(const std::string &design = "chain", const std::string &text = {}, const std::vector<std::string> &libs = {})
            : SdcFixture(design, text, libs)
        {
            {
                le::ext::WriteView view = session.write("scenarios");
                scenario = (*sta::model::ensure_scenarios(view)).front();
                corner = *view.create_rc_corner({.name = "typ"});
            }
            EXPECT_TRUE(run("set_input_transition 0.08 [all_inputs]"));
        }

        // near fF at the driver, r ohms, far fF at the load.
        le::NetParasiticsId wire(const std::string &net, const std::string &from, const std::string &to, double near, double r, double far,
                                 std::optional<le::RcCornerId> at = {})
        {
            le::ext::WriteView view = session.write("extract");
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t a = rc.add_node(), b = rc.add_node();
            add_pin(rc, a, from);
            add_pin(rc, b, to);
            rc.add_resistor(a, b, r);
            rc.add_capacitor(a, near * ff);
            rc.add_capacitor(b, far * ff);
            auto id = rc.create(view, at.value_or(corner), netlist->net_occurrence(netlist->find_net(net)), "mock");
            EXPECT_TRUE(id) << id.error();
            return *id;
        }
        void add_pin(le::ext::ParasiticsBuilder &rc, std::uint32_t node, const std::string &name) const
        {
            const Index pin = netlist->find_pin(name);
            if (netlist->pins()[pin].is_port())
                rc.add_port(node, le::OccurrenceOf<le::PortId>{netlist->pins()[pin].port, {}});
            else
                rc.add_pin(node, netlist->pin_occurrence(pin));
        }

        sta::Result<std::shared_ptr<const DelayCalc>> try_calc()
        {
            le::ext::ReadView view = session.read();
            return engine->delay_calc(view, scenario);
        }
        std::shared_ptr<const DelayCalc> calc()
        {
            auto result = try_calc();
            EXPECT_TRUE(result) << result.error().text;
            return result ? *result : nullptr;
        }

        sta::graph::VertexId vertex(std::string_view pin, const DelayCalc &dc) const
        {
            return dc.graph().vertex(dc.graph().netlist().find_pin(pin));
        }
        sta::graph::EdgeId edge_id(std::string_view from, std::string_view to, const DelayCalc &dc) const
        {
            sta::graph::EdgeId found = sta::graph::none;
            dc.graph().for_each_out(vertex(from, dc),
                                    [&](sta::graph::EdgeId e)
                                    {
                                        if (dc.graph().edges()[e].to == vertex(to, dc))
                                            found = e;
                                    });
            EXPECT_NE(found, sta::graph::none) << from << " -> " << to;
            return found;
        }
        const EdgeTiming &edge(std::string_view from, std::string_view to, const DelayCalc &dc) const { return dc.edge(edge_id(from, to, dc)); }

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            auto set = sta::model::set_option(view, name, value);
            EXPECT_TRUE(set) << set.error().text;
        }
        std::uint64_t reported(std::string_view id) const
        {
            auto c = engine->messages().count(id);
            return c ? c->count : 0;
        }
    };
}

// One resistor between u1 and u2: the pi model is the net itself with u2's
// pin at the far end, and u2/A is one pole of R·C behind u1's ramp.
TEST(RcDelay, OneResistorMatchesHandCalculation)
{
    RcTiming f;
    f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    const auto dc = f.calc();
    ASSERT_TRUE(dc);
    const auto z = f.vertex("u1/Z", *dc);
    const PiModel pi = dc->driver_load(z, late, rise);
    near_rel(pi.c_near, 3 * ff, 1e-6);
    near_rel(pi.r, 2000, 1e-6);
    near_rel(pi.c_far, 18 * ff + inv1_a, 1e-6);
    near_rel(dc->load(z, late, rise), 21 * ff + inv1_a);

    // u1: its table at the effective capacitance, below the total.
    const EdgeTiming &cell = f.edge("u1/A", "u1/Z", *dc);
    const double s = dc->slew(z, late, rise);
    EXPECT_LT(cell.delay[late][fall][rise], inv1_rise(0.06 * ns, 23 * ff) - 1 * ps);
    EXPECT_GT(cell.delay[late][fall][rise], inv1_rise(0.06 * ns, 3 * ff));
    const double ceff = effective_capacitance(pi, 0.8 * s);
    near_rel(s, inv1_rise_t(0.06 * ns, ceff) / span, 2e-3);

    // The wire.
    const double tau = 2000 * 20 * ff;
    const EdgeTiming &net = f.edge("u1/Z", "u2/A", *dc);
    const WireModel one = WireModel::elmore(tau);
    near_rel(net.delay[late][rise][rise], one.crossing(0.5, s) - 0.5 * s, 1e-6);
    near_rel(net.slew[late][rise][rise], (one.crossing(0.8, s) - one.crossing(0.2, s)) / span, 1e-6);
    EXPECT_GT(net.delay[late][rise][rise], 25 * ps);
    // u2 is looked up at the slower transition.
    near_rel(dc->slew(f.vertex("u2/A", *dc), late, rise), net.slew[late][rise][rise]);
    EXPECT_GT(net.slew[late][rise][rise], s);
    // Nets without RC are as before.
    EXPECT_EQ(f.edge("u2/Z", "u3/A", *dc).delay[late][rise][rise], 0.0);
    near_rel(dc->driver_load(f.vertex("u2/Z", *dc), late, rise).total(), inv2_a);
    EXPECT_EQ(f.reported("STA-DLY-007"), 0u);
}

// A net with a load beside the driver and one far away: each has its own
// wire delay, and both share the driver's transition.
TEST(RcDelay, EachLoadHasItsOwnDelay)
{
    const std::string verilog = R"(module two (in, o1, o2); input in; output o1, o2; wire n1;
  INV_X1 u1 (.A(in), .Z(n1));
  INV_X1 u2 (.A(n1), .Z(o1));
  INV_X1 u3 (.A(n1), .Z(o2));
endmodule
)";
    RcTiming f("two", verilog);
    Tree tree;
    {
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        std::vector<std::uint32_t> node;
        for (int i = 0; i < 6; ++i)
            node.push_back(rc.add_node());
        f.add_pin(rc, node[0], "u1/Z");
        f.add_pin(rc, node[1], "u2/A");
        f.add_pin(rc, node[5], "u3/A");
        for (int i = 1; i < 6; ++i)
        {
            rc.add_resistor(node[i - 1], node[i], 400);
            rc.add_capacitor(node[i], 5 * ff);
            tree.add(static_cast<std::uint32_t>(i - 1), 400, 5 * ff + (i == 1 || i == 5 ? inv1_a : 0));
        }
        ASSERT_TRUE(rc.create(view, f.corner, f.netlist->net_occurrence(f.netlist->find_net("n1")), "mock"));
    }
    const auto dc = f.calc();
    ASSERT_TRUE(dc);
    const double s = dc->slew(f.vertex("u1/Z", *dc), late, rise);
    const auto exact = transient(tree, s);
    const EdgeTiming &close = f.edge("u1/Z", "u2/A", *dc), &far = f.edge("u1/Z", "u3/A", *dc);
    near_rel(close.delay[late][rise][rise], exact[1].delay, 0.02);
    near_rel(far.delay[late][rise][rise], exact[5].delay, 0.02);
    near_rel(far.slew[late][rise][rise], exact[5].slew, 0.02);
    EXPECT_GT(far.delay[late][rise][rise], 2 * close.delay[late][rise][rise]);
}

// Ports: a driving cell drives the net's RC through its effective
// capacitance, and a load port's set_load is at its own node.
TEST(RcDelay, Ports)
{
    RcTiming f;
    ASSERT_TRUE(f.run("set_driving_cell -lib_cell INV_X1 -input_transition_rise 0.08 -input_transition_fall 0.08 [get_ports in]"));
    ASSERT_TRUE(f.run("set_load 0.02 [get_ports out]"));
    f.wire("in", "in", "u1/A", 3, 2000, 18);
    f.wire("out", "u4/Z", "out", 1, 1000, 1);
    const auto dc = f.calc();
    ASSERT_TRUE(dc);
    const PortDrive *d = dc->drive(f.netlist->find_port("in"));
    ASSERT_TRUE(d);
    EXPECT_LT(d->delay[late][rise], inv1_rise(0.06 * ns, 23 * ff) - 1 * ps);
    EXPECT_GT(f.edge("in", "u1/A", *dc).delay[late][rise][rise], 25 * ps);
    near_rel(dc->driver_load(f.vertex("u4/Z", *dc), late, fall).c_far, 21 * ff, 1e-6);
    // The port's transition is measured 10-90 %, as it is reported.
    const double s = dc->slew(f.vertex("u4/Z", *dc), late, rise);
    const WireModel one = WireModel::elmore(1000 * 21 * ff);
    near_rel(f.edge("u4/Z", "out", *dc).slew[late][rise][rise], (one.crossing(0.9, s) - one.crossing(0.1, s)) / 0.8, 1e-6);
}

// A net with only a reduced model (SPEF *R_NET) is timed with it: the
// loads' pins are at its far end.
TEST(RcDelay, ReducedOnlyNets)
{
    RcTiming f;
    {
        le::ext::WriteView view = f.session.write("reduced");
        const Index n1 = f.netlist->find_net("n1");
        le::NetParasiticsData data;
        data.rc_corner = f.corner;
        data.net = f.netlist->net_occurrence(n1);
        data.source = "spef:r.spef";
        data.node_count = 2;
        data.node_pins = {f.netlist->pin_occurrence(f.netlist->find_pin("u1/Z")), f.netlist->pin_occurrence(f.netlist->find_pin("u2/A"))};
        data.node_pin_index = le::SharedArray<unsigned int>{0u, 1u};
        data.c1 = 3 * ff;
        data.r = 2000;
        data.c2 = 18 * ff;
        ASSERT_TRUE(view.create_net_parasitics(data));
    }
    const auto dc = f.calc();
    ASSERT_TRUE(dc);
    const auto z = f.vertex("u1/Z", *dc);
    near_rel(dc->wire_capacitance(f.netlist->find_net("n1"), late, rise), 21 * ff);
    near_rel(dc->driver_load(z, late, rise).c_far, 18 * ff + inv1_a, 1e-6);
    const double s = dc->slew(z, late, rise);
    near_rel(f.edge("u1/Z", "u2/A", *dc).delay[late][rise][rise], WireModel::elmore(2000 * 20 * ff).crossing(0.5, s) - 0.5 * s, 1e-6);
}

// RC that doesn't join a driver to every pin is an error naming them, not a
// guess, and repairing it is enough.
TEST(RcDelay, OpenRcIsAnError)
{
    RcTiming f;
    const auto create = [&](bool with_load)
    {
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        const std::uint32_t a = rc.add_node(), b = rc.add_node(), c = rc.add_node();
        f.add_pin(rc, a, "u1/Z");
        if (with_load)
            f.add_pin(rc, c, "u2/A");
        rc.add_resistor(a, b, 100);
        rc.add_capacitor(b, 1 * ff);
        auto id = rc.create(view, f.corner, f.netlist->net_occurrence(f.netlist->find_net("n1")), "mock");
        return *id;
    };
    const auto remove = [&](le::NetParasiticsId id) { EXPECT_TRUE(f.session.write("delete").delete_net_parasitics(id)); };

    const auto open = create(true);
    auto result = f.try_calc();
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().id, "STA-DLY-006");
    EXPECT_EQ(result.error().text, "the RC of net n1 (mock) doesn't connect u1/Z to u2/A");
    // It isn't kept as a result: asking again fails again.
    EXPECT_FALSE(f.try_calc());
    remove(open);
    EXPECT_TRUE(f.try_calc());

    const auto missing = create(false);
    result = f.try_calc();
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().text, "the RC of net n1 (mock) has no node for u2/A");
    // An ideal net's RC isn't used.
    ASSERT_TRUE(f.run("set_ideal_network -no_propagate [get_nets n1]"));
    EXPECT_TRUE(f.try_calc());
    remove(missing);
    EXPECT_TRUE(f.try_calc());
}

// The delays are saved until the database changes. Each thing the RC part
// depends on: read them, change only that, and read them again; then undo it.
TEST(RcDelay, FollowsEverythingItDependsOn)
{
    RcTiming f;
    ASSERT_TRUE(f.run("set_load 0.005 [get_ports out]"));
    const auto rc = f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    f.wire("out", "u4/Z", "out", 1, 1000, 1);
    const auto n3 = f.wire("n3", "u3/Z", "u4/A", 1, 1000, 5);
    le::StaCornerId sta_corner;
    {
        le::ext::ReadView view = f.session.read();
        sta_corner = view.root().get_sta_scenario(f.scenario)->corner;
    }
    const auto edit = [&](auto change)
    {
        le::ext::WriteView view = f.session.write("change");
        change(view);
    };
    // A coupling from n1 to n3, for the coupling factor.
    edit([&](le::ext::WriteView &view)
         {
             le::NetParasiticsChanges c;
             c.cc_node = le::SharedArray<unsigned int>{1u};
             c.cc_other = std::vector<le::NetParasiticsId>{n3};
             c.cc_other_node = le::SharedArray<unsigned int>{1u};
             c.cc_farads = le::SharedArray<double>{4 * ff};
             ASSERT_TRUE(view.update_net_parasitics(rc, c));
         });

    struct Values
    {
        double cell, n1, n3, out;
        bool operator==(const Values &) const = default;
    };
    const auto read = [&]
    {
        const auto dc = f.calc();
        return Values{f.edge("u1/A", "u1/Z", *dc).delay[late][fall][rise], f.edge("u1/Z", "u2/A", *dc).delay[late][rise][rise],
                      f.edge("u3/Z", "u4/A", *dc).delay[late][rise][rise], f.edge("u4/Z", "out", *dc).slew[late][rise][rise]};
    };
    // What changed, by name; every change is then undone, and the first
    // values must come back.
    const auto check = [&](const char *what, auto change, auto expect)
    {
        SCOPED_TRACE(what);
        const Values before = read();
        change();
        const Values after = read();
        expect(before, after);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(read(), before);
    };
    using V = const Values &;
    const auto net_changes = [&](le::NetParasiticsChanges c)
    { return [&f, &edit, rc, c] { edit([&](le::ext::WriteView &view) { EXPECT_TRUE(view.update_net_parasitics(rc, c)); }); }; };
    const auto corner_changes = [&](le::RcCornerChanges c)
    { return [&f, &edit, c] { edit([&](le::ext::WriteView &view) { EXPECT_TRUE(view.update_rc_corner(f.corner, c)); }); }; };
    const auto option = [&](const char *name, const char *value) { return [&f, name, value] { f.option(name, value); }; };
    const auto sdc = [&](const char *command) { return [&f, command] { EXPECT_TRUE(f.run(command)); }; };
    const auto grows = [](V a, V b) { EXPECT_GT(b.n1, a.n1); };

    {
        le::NetParasiticsChanges c;
        c.res_ohms = le::SharedArray<double>{3000.0};
        check("the net's resistances", net_changes(c), grows);
    }
    {
        le::NetParasiticsChanges c;
        c.cap_farads = le::SharedArray<double>{3 * ff, 25 * ff};
        check("the net's capacitances", net_changes(c), grows);
    }
    {
        le::NetParasiticsChanges c;
        c.cc_farads = le::SharedArray<double>{8 * ff};
        check("the net's couplings", net_changes(c),
              [](V a, V b)
              {
                  EXPECT_GT(b.n1, a.n1);
                  EXPECT_GT(b.n3, a.n3); // seen from the other net too
              });
    }
    {
        le::NetParasiticsChanges c;
        c.node_pin_index = le::SharedArray<unsigned int>{0u, 0u};
        check("the node a pin is on", net_changes(c), [](V, V b) { EXPECT_EQ(b.n1, 0.0); });
    }
    {
        le::RcCornerChanges c;
        c.resistance_scale = 1.5;
        check("the resistance scale", corner_changes(c), grows);
        c = {};
        c.capacitance_scale = 1.5;
        check("the capacitance scale", corner_changes(c), grows);
        c = {};
        c.coupling_scale = 1.5;
        check("the coupling scale", corner_changes(c), grows);
    }
    check("the coupling factor", option("coupling_cap_factor", "2"), grows);
    check("the port transition measure", option("transition_upper_pct", "80"), [](V a, V b) { EXPECT_NE(b.out, a.out); });
    check("the port transition measure's lower end", option("transition_lower_pct", "20"), [](V a, V b) { EXPECT_NE(b.out, a.out); });
    check("the driving cell", sdc("set_driving_cell -lib_cell INV_X1 [get_ports in]"), [](V a, V b) { EXPECT_NE(b.n1, a.n1); });
    check("a load port's capacitance", sdc("set_load 0.03 [get_ports out]"), [](V a, V b) { EXPECT_GT(b.out, a.out); });
    check("a load port's wire capacitance", sdc("set_load -wire_load 0.03 [get_ports out]"), [](V a, V b) { EXPECT_GT(b.out, a.out); });
    check("a set_load on the net", sdc("set_load 0.01 [get_nets n1]"), [](V, V b) { EXPECT_EQ(b.n1, 0.0); });
    check("an ideal net", sdc("set_ideal_network -no_propagate [get_nets n1]"), [](V, V b) { EXPECT_EQ(b.n1, 0.0); });
    check("the driver's input transition", sdc("set_input_transition 0.4 [get_ports in]"), [](V a, V b) { EXPECT_NE(b.n1, a.n1); });
    // Another RC corner, then the STA corner naming it.
    le::RcCornerId other;
    edit([&](le::ext::WriteView &view) { other = *view.create_rc_corner({.name = "slow"}); });
    edit([&](le::ext::WriteView &view)
         {
             le::StaCornerChanges c;
             c.rc_corner_early = "typ";
             ASSERT_TRUE(view.update_sta_corner(sta_corner, c));
         });
    f.wire("n1", "u1/Z", "u2/A", 3, 4000, 18, other);
    check("the corner's RC corner",
          [&]
          {
              edit([&](le::ext::WriteView &view)
                   {
                       le::StaCornerChanges c;
                       c.rc_corner_late = "slow";
                       EXPECT_TRUE(view.update_sta_corner(sta_corner, c));
                   });
          },
          grows);
    // Early analysis keeps its own corner's RC.
    edit([&](le::ext::WriteView &view)
         {
             le::StaCornerChanges c;
             c.rc_corner_late = "slow";
             ASSERT_TRUE(view.update_sta_corner(sta_corner, c));
         });
    const auto dc = f.calc();
    const EdgeTiming &t = f.edge("u1/Z", "u2/A", *dc);
    EXPECT_GT(t.delay[late][rise][rise], 1.25 * t.delay[early][rise][rise]);
}

// The rest of what the saved delays depend on: the pins' capacitances in the
// library, per transition, and the netlist.
TEST(RcDelay, FollowsTheLibraryAndTheNetlist)
{
    RcTiming f;
    f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    const auto delay = [&](int rf)
    {
        const auto dc = f.calc();
        return f.edge("u1/Z", "u2/A", *dc).delay[late][rf][rf];
    };
    const double rising = delay(rise), falling = delay(fall);
    le::LibertyPinId a;
    double before = 0;
    {
        le::ext::ReadView view = f.session.read();
        const le::Root &root = view.root();
        const auto pins = view.get_liberty_pins();
        ASSERT_TRUE(pins);
        for (le::LibertyPinId id : *pins)
        {
            const le::LibertyPinData *pin = root.get_liberty_pin(id);
            if (pin->name == "A" && root.get_liberty_cell(pin->cell)->name == "INV_X1")
                a = id;
        }
        ASSERT_TRUE(root.get_liberty_pin(a));
        before = root.get_liberty_pin(a)->fall_capacitance;
    }
    const auto set = [&](double farads)
    {
        le::LibertyPinChanges c;
        c.fall_capacitance = farads;
        EXPECT_TRUE(f.session.write("library").update_liberty_pin(a, c));
    };
    set(12 * ff);
    EXPECT_EQ(delay(rise), rising);
    EXPECT_GT(delay(fall), 1.2 * falling);
    set(before);
    EXPECT_EQ(delay(fall), falling);

    // Another load on the net, which its RC doesn't know.
    {
        le::ext::WriteView view = f.session.write("rewire");
        le::PinChanges c;
        c.net = f.netlist->net_occurrence(f.netlist->find_net("n1")).id;
        ASSERT_TRUE(view.update_pin(f.netlist->pin_occurrence(f.netlist->find_pin("u4/A")).id, c));
    }
    const auto result = f.try_calc();
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().text, "the RC of net n1 (mock) has no node for u4/A");
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(delay(rise), rising);
}

// A net with two drivers is reduced once from each, with the other driver's
// pin capacitance as load.
TEST(RcDelay, SeveralDrivers)
{
    const std::string verilog = R"(module bus (a, b, ea, eb, out); input a, b, ea, eb; output out; wire n;
  TBUF_X1 u1 (.A(a), .EN(ea), .Z(n));
  TBUF_X1 u2 (.A(b), .EN(eb), .Z(n));
  INV_X1 u3 (.A(n), .Z(out));
endmodule
)";
    RcTiming f("bus", verilog);
    {
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        const std::uint32_t first = rc.add_node(), second = rc.add_node(), load = rc.add_node();
        f.add_pin(rc, first, "u1/Z");
        f.add_pin(rc, second, "u2/Z");
        f.add_pin(rc, load, "u3/A");
        rc.add_resistor(first, second, 1000);
        rc.add_resistor(second, load, 500);
        rc.add_capacitor(second, 5 * ff);
        rc.add_capacitor(load, 10 * ff);
        ASSERT_TRUE(rc.create(view, f.corner, f.netlist->net_occurrence(f.netlist->find_net("n")), "mock"));
    }
    const auto dc = f.calc();
    ASSERT_TRUE(dc);
    const auto z1 = f.vertex("u1/Z", *dc), z2 = f.vertex("u2/Z", *dc);
    // Totals leave out each driver's own pin; the drivers are alike.
    const double other = dc->load(z1, late, rise) - 15 * ff - inv1_a;
    EXPECT_GT(other, 0);
    const auto elmore = [&](const char *from)
    {
        const WireMoments *m = dc->wire(f.edge_id(from, "u3/A", *dc), late, rise);
        return m ? m->m1 : -1;
    };
    near_rel(elmore("u1/Z"), 1000 * (15 * ff + inv1_a + other) + 500 * (10 * ff + inv1_a), 1e-6);
    near_rel(elmore("u2/Z"), 500 * (10 * ff + inv1_a), 1e-6);
    near_rel(dc->driver_load(z2, late, rise).total(), dc->load(z2, late, rise), 1e-6);
}

// A cell whose transition jumps with load has no effective capacitance to
// settle at: the last value is used, and a warning counts it.
TEST(RcDelay, UnsettledEffectiveCapacitanceIsWarned)
{
    const std::string axes = R"(index_1 ("0.01, 0.5"); index_2 ("0.001, 0.01, 0.01000001, 0.1");)";
    const std::string flat = axes + R"( values ("0.02, 0.03, 0.03, 0.12", "0.05, 0.06, 0.06, 0.15");)";
    const std::string jump = axes + R"( values ("0.2, 0.2, 0.01, 0.01", "0.2, 0.2, 0.01, 0.01");)";
    const std::string lib = std::format(R"(library (lib_jump) {{
  delay_model : table_lookup; time_unit : "1ns"; capacitive_load_unit (1, pf); pulling_resistance_unit : "1kohm";
  lu_table_template (t4) {{ variable_1 : input_net_transition; variable_2 : total_output_net_capacitance; {0} }}
  cell (JUMP) {{ area : 1;
    pin (A) {{ direction : input; capacitance : 0.002; }}
    pin (Z) {{ direction : output; function : "A";
      timing () {{ related_pin : "A"; timing_sense : positive_unate;
        cell_rise (t4) {{ {1} }} cell_fall (t4) {{ {1} }} rise_transition (t4) {{ {2} }} fall_transition (t4) {{ {2} }} }} }} }} }}
)",
                                        axes, flat, jump);
    const std::string verilog = R"(module JUMP (A, Z); input A; output Z; endmodule
module jump (in, out); input in; output out; wire n1;
  JUMP u1 (.A(in), .Z(n1));
  INV_X1 u2 (.A(n1), .Z(out));
endmodule
)";
    RcTiming f("jump", verilog, {lib});
    f.wire("n1", "u1/Z", "u2/A", 1, 2000, 28);
    const auto dc = f.calc();
    ASSERT_TRUE(dc);
    EXPECT_TRUE(f.edge("u1/A", "u1/Z", *dc).unsettled);
    EXPECT_EQ(dc->stats().unsettled_edges, 1u);
    EXPECT_EQ(f.reported("STA-DLY-007"), 1u);
    const PiModel pi = dc->driver_load(f.vertex("u1/Z", *dc), late, rise);
    EXPECT_GT(f.edge("u1/A", "u1/Z", *dc).delay[late][rise][rise], 0);
    EXPECT_GT(pi.c_far, 0);
}

// Arrivals and slack are made of these delays: a wire's resistance moves both
// by its own delay, they follow a change of it, and RC that can't be timed
// refuses them, instead of leaving the last ones.
TEST(RcDelay, ArrivalsAndSlackFollow)
{
    RcTiming f;
    for (const char *command : {"create_clock -name v -period 10", "set_input_delay 1 -clock v [get_ports in]", "set_output_delay 1 -clock v [get_ports out]"})
        ASSERT_TRUE(f.run(command)) << command;
    const auto rc = f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    const auto slacks = [&]
    {
        le::ext::ReadView view = f.session.read();
        return f.engine->slacks(view, f.scenario);
    };
    const auto arrival = [&](const sta::search::Slacks &s, std::string_view pin, int rf)
    {
        const sta::graph::TimingGraph &graph = s.arrivals().graph();
        const auto data = s.arrivals().at(graph.vertex(graph.netlist().find_pin(pin)));
        EXPECT_EQ(data.size(), 1u) << pin;
        return data.front().v[late][rf];
    };
    // Every delay on the way to out, for its late rise and fall.
    const auto consistent = [&](const sta::search::Slacks &s)
    {
        const auto dc = f.calc();
        near_rel(arrival(s, "u2/A", rise) - arrival(s, "u1/Z", rise), f.edge("u1/Z", "u2/A", *dc).delay[late][rise][rise], 1e-6);
        const auto out = s.arrivals().graph().vertex(s.arrivals().graph().netlist().find_pin("out"));
        near_rel(s.slack(out, late), 9 * ns - std::max(arrival(s, "out", rise), arrival(s, "out", fall)), 1e-9);
        return s.slack(out, late);
    };
    const auto before = slacks();
    ASSERT_TRUE(before) << before.error().text;
    const double first = consistent(**before);

    const auto resistance = [&](double ohms)
    {
        le::NetParasiticsChanges c;
        c.res_ohms = le::SharedArray<double>{ohms};
        EXPECT_TRUE(f.session.write("resistance").update_net_parasitics(rc, c));
    };
    resistance(6000);
    const auto after = slacks();
    ASSERT_TRUE(after);
    EXPECT_LT(consistent(**after), first - 20 * ps);
    f.option("wire_delay_model", "elmore");
    ASSERT_TRUE(slacks());
    ASSERT_TRUE(f.session.write().undo());
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(consistent(**slacks()), first);

    {
        le::NetParasiticsChanges c;
        c.node_count = 3;
        c.node_pin_index = le::SharedArray<unsigned int>{0u, 2u};
        EXPECT_TRUE(f.session.write("open").update_net_parasitics(rc, c));
    }
    const auto open = slacks();
    ASSERT_FALSE(open);
    EXPECT_EQ(open.error().id, "STA-DLY-006");
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(consistent(**slacks()), first);
}

// wire_delay_model elmore: one pole, whatever the moments say.
TEST(RcDelay, ElmoreOption)
{
    RcTiming f;
    {
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        const std::uint32_t a = rc.add_node(), b = rc.add_node(), c = rc.add_node();
        f.add_pin(rc, a, "u1/Z");
        f.add_pin(rc, b, "u2/A");
        rc.add_resistor(a, b, 500);
        rc.add_resistor(b, c, 2000);
        rc.add_capacitor(b, 1 * ff);
        rc.add_capacitor(c, 20 * ff);
        ASSERT_TRUE(rc.create(view, f.corner, f.netlist->net_occurrence(f.netlist->find_net("n1")), "mock"));
    }
    const auto best = f.calc();
    f.option("wire_delay_model", "elmore");
    const auto dc = f.calc();
    const double s = dc->slew(f.vertex("u1/Z", *dc), late, rise);
    const double delay = f.edge("u1/Z", "u2/A", *dc).delay[late][rise][rise];
    near_rel(delay, WireModel::elmore(500 * (21 * ff + inv1_a)).crossing(0.5, s) - 0.5 * s, 1e-6);
    // Elmore overstates a load whose capacitance is behind more resistance.
    EXPECT_LT(f.edge("u1/Z", "u2/A", *best).delay[late][rise][rise], 0.95 * delay);
}

// Reductions run in parallel; the result is the same for any thread count.
TEST(RcDelay, ParallelEqualsSerial)
{
    std::string verilog = "module wide (in, ", body;
    for (int i = 0; i < 300; ++i)
    {
        verilog += std::format("out{}{}", i, i + 1 < 300 ? ", " : ");\n  input in;\n");
        body += std::format("  output out{0}; wire w{0};\n  INV_X1 a{0} (.A(in), .Z(w{0}));\n  BUF_X1 b{0} (.A(w{0}), .Z(out{0}));\n", i);
    }
    RcTiming f("wide", verilog + body + "endmodule\n");
    for (int i = 0; i < 300; ++i)
        f.wire(std::format("w{}", i), std::format("a{}/Z", i), std::format("b{}/A", i), 1 + i % 5, 100 + 37 * i, 2 + i % 11);
    const auto parallel = f.calc();
    ASSERT_TRUE(parallel);
    le::ext::ReadView view = f.session.read();
    Inputs in;
    in.graph = *f.engine->graph(view);
    const le::StaScenarioData *s = view.root().get_sta_scenario(f.scenario);
    for (bool late : {false, true})
    {
        in.binding[late] = *f.engine->corner_binding(view, s->corner, late);
        in.rc_corner[late] = f.corner;
    }
    in.parasitics = *f.engine->parasitics(view);
    in.sdc = f.engine->compiled_sdc(view, s->mode);
    const auto serial = *DelayCalc::run(view.root(), in, nullptr, nullptr);
    for (sta::graph::EdgeId e = 0; e < serial->graph().edges().size(); ++e)
        for (int mm : {early, late})
            for (int i : {rise, fall})
                for (int o : {rise, fall})
                {
                    const double a = serial->edge(e).delay[mm][i][o], b = parallel->edge(e).delay[mm][i][o];
                    EXPECT_TRUE((a != a && b != b) || a == b) << e;
                }
}

// The report works the delays out again and must agree with them.
TEST(RcDelay, ReportShowsTheCalculation)
{
    RcTiming f;
    f.wire("n1", "u1/Z", "u2/A", 3, 2000, 18);
    const auto dc = f.calc();
    const auto report = [&](std::string_view from, std::string_view to, int mm = late)
    {
        const sta::report::DelayCalculationOptions options{.min_max = mm, .units = {}, .digits = 6};
        return sta::report::delay_calculation(*dc, f.netlist->find_pin(from), f.netlist->find_pin(to), options);
    };
    const auto cell = report("u1/A", "u1/Z");
    ASSERT_TRUE(cell) << cell.error().text;
    const double delay = f.edge("u1/A", "u1/Z", *dc).delay[late][fall][rise];
    for (const std::string &text :
         {std::string("u1/A fall -> u1/Z rise"), std::string("Input transition: 0.080000 ns (10-90%)"),
          std::string("as a pi model: 0.003000 pF near, 2.000000 kohm, 0.020000 pF far"),
          std::format("Delay table cell_rise: {:.6f} ns", delay / ns), std::format("    Delay: {:.6f} ns", delay / ns),
          std::string("input_net_transition 0.060000 ns between ")})
        EXPECT_NE(cell->find(text), std::string::npos) << text << "\nin\n" << *cell;
    const auto net = report("u1/Z", "u2/A", early);
    ASSERT_TRUE(net);
    for (const char *text : {"Net arc: n1", "Elmore delay: 0.040000 ns", "Wire response: one pole, time constants 0.040000 ns"})
        EXPECT_NE(net->find(text), std::string::npos) << text << "\nin\n" << *net;
    const auto lumped = report("u2/Z", "u3/A");
    ASSERT_TRUE(lumped);
    EXPECT_NE(lumped->find("no resistance"), std::string::npos) << *lumped;
    // Arcs that case analysis turns off, a net's too.
    ASSERT_TRUE(f.run("set_case_analysis 0 [get_pins u2/A]"));
    const auto blocked = f.calc();
    const auto off = sta::report::delay_calculation(*blocked, f.netlist->find_pin("u2/Z"), f.netlist->find_pin("u3/A"), {});
    ASSERT_TRUE(off);
    EXPECT_NE(off->find("Net arc: n2\n  No transition is timed through this arc"), std::string::npos) << *off;
    const auto none = report("u1/A", "u3/Z");
    ASSERT_FALSE(none);
    EXPECT_EQ(none.error().id, "STA-DLY-008");
}
