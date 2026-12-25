// The crosstalk victim solver (STA-121, plan §5.10.2): against the closed
// form of a victim without wire resistance, an exact charge balance and a
// fine-stepped solution of the whole network that shares none of its code.

#include "parasitics/elimination.hpp"
#include "si/victim.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

namespace
{
    using namespace sta::si;

    constexpr double ff = 1e-15, ps = 1e-12;

    // A victim driven at node 0, with one aggressor.
    struct Net
    {
        std::uint32_t nodes = 1;
        std::vector<std::uint32_t> a, b;
        std::vector<double> ohms, caps{0};
        std::vector<Injection> couplings;
        double driver_ohms = 1000;

        std::uint32_t add(std::uint32_t from, double r, double c)
        {
            a.push_back(from);
            b.push_back(nodes);
            ohms.push_back(r);
            caps.push_back(c);
            return nodes++;
        }
        void join(std::uint32_t from, std::uint32_t to, double r)
        {
            a.push_back(from);
            b.push_back(to);
            ohms.push_back(r);
        }
        void couple(std::uint32_t node, double c)
        {
            couplings.push_back({node, c});
            caps[node] += c;
        }
        Victim victim() const { return {nodes, {.a = a, .b = b, .ohms = ohms}, caps, 0, driver_ohms}; }
        std::vector<std::uint32_t> every_node() const
        {
            std::vector<std::uint32_t> out(nodes);
            for (std::uint32_t k = 0; k < nodes; ++k)
                out[k] = k;
            return out;
        }
        std::vector<Pulse> noise(double ramp, const SolverOptions &options = {}) const
        {
            const auto solver = VictimSolver::of(victim(), options);
            EXPECT_TRUE(solver) << solver.error().text;
            auto pulses = solver->noise(couplings, ramp, every_node());
            EXPECT_TRUE(pulses) << pulses.error().text;
            return *pulses;
        }

        // G with the driver's resistance, dense.
        std::vector<double> conductance() const
        {
            std::vector<double> g(nodes * nodes, 0.0);
            g[0] = 1 / driver_ohms;
            for (std::size_t i = 0; i < a.size(); ++i)
            {
                const double s = 1 / ohms[i];
                g[a[i] * nodes + a[i]] += s;
                g[b[i] * nodes + b[i]] += s;
                g[a[i] * nodes + b[i]] -= s;
                g[b[i] * nodes + a[i]] -= s;
            }
            return g;
        }
    };

    // Gauss-Jordan.
    std::vector<double> inverse(std::vector<double> m, std::size_t n)
    {
        std::vector<double> out(n * n, 0.0);
        for (std::size_t i = 0; i < n; ++i)
            out[i * n + i] = 1;
        for (std::size_t i = 0; i < n; ++i)
        {
            const double d = m[i * n + i];
            for (std::size_t k = 0; k < n; ++k)
            {
                m[i * n + k] /= d;
                out[i * n + k] /= d;
            }
            for (std::size_t j = 0; j < n; ++j)
                if (const double f = m[j * n + i]; j != i && f != 0)
                    for (std::size_t k = 0; k < n; ++k)
                    {
                        m[j * n + k] -= f * m[i * n + k];
                        out[j * n + k] -= f * out[i * n + k];
                    }
        }
        return out;
    }

    struct Measured
    {
        double peak = 0, peak_time = 0, width = 0;
    };

    // Every node's pulse by backward Euler in very many steps, extrapolated
    // from two step sizes.
    std::vector<Measured> reference(const Net &net, double ramp)
    {
        const std::size_t n = net.nodes;
        double slowest = 0;
        for (double c : net.caps)
        {
            double r = net.driver_ohms;
            for (double o : net.ohms)
                r += o;
            slowest += r * c;
        }
        const auto run = [&](int steps)
        {
            const double dt = ramp / steps;
            std::vector<double> m = net.conductance(), inject(n, 0.0);
            for (std::size_t i = 0; i < n; ++i)
                m[i * n + i] += net.caps[i] / dt;
            for (const Injection &c : net.couplings)
                inject[c.node] += c.farads / ramp;
            m = inverse(std::move(m), n);
            std::vector<std::vector<double>> v{std::vector<double>(n, 0.0)};
            for (std::size_t k = 1; k * dt < ramp + 8 * slowest; ++k)
            {
                std::vector<double> rhs(n), next(n, 0.0);
                for (std::size_t i = 0; i < n; ++i)
                    rhs[i] = net.caps[i] / dt * v.back()[i] + (k <= static_cast<std::size_t>(steps) ? inject[i] : 0);
                for (std::size_t i = 0; i < n; ++i)
                    for (std::size_t j = 0; j < n; ++j)
                        next[i] += m[i * n + j] * rhs[j];
                v.push_back(std::move(next));
                if (k > static_cast<std::size_t>(steps) && std::ranges::max(v.back()) < 1e-4)
                    break;
            }
            std::vector<Measured> out(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                std::size_t top = 0;
                for (std::size_t k = 0; k < v.size(); ++k)
                    if (v[k][i] > v[top][i])
                        top = k;
                const double half = v[top][i] / 2;
                std::size_t up = top, down = top;
                while (up > 0 && v[up - 1][i] >= half)
                    --up;
                while (down + 1 < v.size() && v[down + 1][i] >= half)
                    ++down;
                const auto cross = [&](std::size_t from, std::size_t to) { return from + (half - v[from][i]) / (v[to][i] - v[from][i]); };
                if (up > 0 && down + 1 < v.size())
                    out[i] = {v[top][i], top * dt, (cross(down, down + 1) - cross(up - 1, up)) * dt};
            }
            return out;
        };
        const auto coarse = run(1000), fine = run(2000);
        std::vector<Measured> out(n);
        for (std::size_t i = 0; i < n; ++i)
            out[i] = {2 * fine[i].peak - coarse[i].peak, fine[i].peak_time, 2 * fine[i].width - coarse[i].width};
        return out;
    }

    Net random_tree(std::mt19937 &random, std::uint32_t nodes)
    {
        const auto log_uniform = [&](double low, double high)
        { return low * std::pow(high / low, std::uniform_real_distribution<>(0, 1)(random)); };
        Net net;
        net.driver_ohms = log_uniform(100, 10000);
        net.caps[0] = log_uniform(0.1 * ff, 2 * ff);
        while (net.nodes < nodes)
        {
            const std::uint32_t from = std::uniform_int_distribution<std::uint32_t>(net.nodes > 3 ? net.nodes - 3 : 0, net.nodes - 1)(random);
            net.add(from, log_uniform(10, 2000), log_uniform(0.1 * ff, 5 * ff));
        }
        for (int i = 0; i < 3; ++i)
            net.couple(std::uniform_int_distribution<std::uint32_t>(0, nodes - 1)(random), log_uniform(0.5 * ff, 5 * ff));
        return net;
    }
    double random_ramp(std::mt19937 &random) { return 5 * ps * std::pow(40.0, std::uniform_real_distribution<>(0, 1)(random)); }

    double area(const Pulse &p)
    {
        double sum = 0;
        for (std::size_t i = 1; i < p.times.size(); ++i)
            sum += (p.volts[i] + p.volts[i - 1]) / 2 * (p.times[i] - p.times[i - 1]);
        return sum;
    }

    void near_rel(double actual, double expected, double rel) { EXPECT_NEAR(actual, expected, std::abs(expected) * rel); }
}

// The closed form itself: its limits, and its value on a round case.
TEST(VictimSolver, ClosedForm)
{
    // 1 kohm, 10 fF: tau = 10 ps, and a 10 ps ramp.
    const LumpedPulse p = lumped_pulse(1000, 4 * ff, 6 * ff, 10 * ps);
    near_rel(p.peak, 0.4 * (1 - std::exp(-1.0)), 1e-12);
    near_rel(p.peak_time, 10 * ps, 1e-12);
    // Half the peak is reached at -tau·ln(1 - (1 - 1/e)/2), and again tau·ln 2 after the ramp.
    near_rel(p.width, (10 + 10 * std::numbers::ln2 + 10 * std::log(1 - (1 - std::exp(-1.0)) / 2)) * ps, 1e-12);
    // A step shares the charge; a slow ramp drives a current through the resistance.
    near_rel(lumped_pulse(1000, 4 * ff, 6 * ff, 0).peak, 0.4, 1e-12);
    near_rel(lumped_pulse(1000, 4 * ff, 6 * ff, 0).width, 10 * std::numbers::ln2 * ps, 1e-12);
    near_rel(lumped_pulse(1000, 4 * ff, 6 * ff, 1e-20).peak, 0.4, 1e-6);
    near_rel(lumped_pulse(1000, 4 * ff, 6 * ff, 1e6 * ps).peak, 4e-6, 1e-9);
    EXPECT_EQ(lumped_pulse(0, 4 * ff, 6 * ff, 10 * ps).peak, 0);
    EXPECT_EQ(lumped_pulse(1000, 0, 6 * ff, 10 * ps).peak, 0);
}

// Without wire resistance the solver gives the closed form, from ramps a
// thousand times faster than the net to a thousand times slower.
TEST(VictimSolver, MatchesTheClosedForm)
{
    Net net;
    net.caps[0] = 6 * ff;
    net.couple(0, 4 * ff);
    for (double ratio = 1e-3; ratio < 2e3; ratio *= std::sqrt(10.0))
    {
        SCOPED_TRACE(ratio);
        const double ramp = ratio * 10 * ps;
        const Pulse p = net.noise(ramp).front();
        const LumpedPulse exact = lumped_pulse(1000, 4 * ff, 6 * ff, ramp);
        near_rel(p.peak, exact.peak, 0.002);
        near_rel(p.at(exact.peak_time), exact.peak, 0.002);
        near_rel(p.width(), exact.width, 0.01);
    }
    // A step.
    const Pulse step = net.noise(0).front();
    near_rel(step.peak, 0.4, 0.002);
    near_rel(step.width(), 10 * std::numbers::ln2 * ps, 0.01);
}

// Whole nets against a fine-stepped solution.
TEST(VictimSolver, MatchesAFineTransient)
{
    std::mt19937 random(121);
    for (int i = 0; i < 40; ++i)
    {
        SCOPED_TRACE(i);
        Net net = random_tree(random, 8);
        if (i % 2)
            net.join(1, 7, 500);
        const double ramp = random_ramp(random);
        const auto pulses = net.noise(ramp);
        const auto expected = reference(net, ramp);
        double highest = 0;
        for (const Measured &m : expected)
            highest = std::max(highest, m.peak);
        for (std::uint32_t k = 0; k < net.nodes; ++k)
        {
            SCOPED_TRACE(k);
            near_rel(pulses[k].peak, expected[k].peak, 0.01);
            if (expected[k].peak > 0.1 * highest)
                near_rel(pulses[k].width(), expected[k].width, 0.02);
        }
    }
}

// The area under a pulse is exactly the charge times the resistance the two
// nodes' ways to the rail share: a check of whole waveforms.
TEST(VictimSolver, BalancesCharge)
{
    std::mt19937 random(7);
    SolverOptions fine;
    fine.tail = 1e-5;
    for (int i = 0; i < 40; ++i)
    {
        SCOPED_TRACE(i);
        Net net = random_tree(random, 30);
        if (i % 2)
            net.join(0, 29, 300);
        const std::vector<double> r = inverse(net.conductance(), net.nodes);
        const auto pulses = net.noise(random_ramp(random), fine);
        for (std::uint32_t k = 0; k < net.nodes; ++k)
        {
            double expected = 0;
            for (const Injection &c : net.couplings)
                expected += c.farads * r[k * net.nodes + c.node];
            near_rel(area(pulses[k]), expected, 0.01);
        }
    }
}

// Solving a network with other conductances to ground, against a dense
// inverse: trees, loops and a grid, which elimination fills in.
TEST(Elimination, MatchesADenseInverse)
{
    std::mt19937 random(11);
    std::uniform_real_distribution<> any(0, 1);
    for (std::uint32_t nodes : {1u, 2u, 9u, 49u})
        for (int kind : {0, 1, 2})
        {
            SCOPED_TRACE(nodes);
            SCOPED_TRACE(kind);
            Net net = random_tree(random, nodes);
            if (kind > 0 && nodes > 2)
                for (std::uint32_t k = 0; k < nodes; k += kind == 1 ? 7 : 1)
                    net.join(k, (k + 7) % nodes == k ? (k + 1) % nodes : (k + 7) % nodes, 10 + 1000 * any(random));
            const auto topology = sta::parasitics::Topology::of(net.nodes, net.victim().resistors, 0);
            ASSERT_TRUE(topology);
            const sta::parasitics::Elimination elimination(*topology);
            sta::parasitics::Elimination::Factor factor(elimination);
            const auto &place = elimination.places();
            const auto placed = [&](const std::vector<double> &by_node)
            {
                std::vector<double> out(nodes);
                for (std::uint32_t k = 0; k < nodes; ++k)
                    out[place[k]] = by_node[k];
                return out;
            };
            for (int again = 0; again < 3; ++again)
            {
                std::vector<double> ground(nodes), b(nodes), g = net.conductance();
                g[0] -= 1 / net.driver_ohms;
                for (std::uint32_t k = 0; k < nodes; ++k)
                {
                    ground[k] = std::pow(10, -6 + 4 * any(random));
                    g[k * nodes + k] += ground[k];
                    b[k] = any(random) * 1e-3;
                }
                const std::vector<double> dense = inverse(g, nodes);
                std::vector<double> x = placed(b);
                factor.set(placed(ground));
                factor.solve(x);
                for (std::uint32_t k = 0; k < nodes; ++k)
                {
                    double expected = 0;
                    for (std::uint32_t j = 0; j < nodes; ++j)
                        expected += dense[k * nodes + j] * b[j];
                    near_rel(x[place[k]], expected, 1e-9);
                }
                // Node 0 held at 0 V is one with no resistance to ground.
                std::vector<double> held = placed(b), nearly = held;
                ground[0] = std::numeric_limits<double>::infinity();
                factor.set(placed(ground));
                factor.solve(held);
                ground[0] = 1e12;
                factor.set(placed(ground));
                factor.solve(nearly);
                EXPECT_EQ(held[place[0]], 0);
                for (std::uint32_t k = 1; k < nodes; ++k)
                    near_rel(held[place[k]], nearly[place[k]], 1e-6);
            }
        }
}

// A receiver beside a strong driver, with the noise far out on the wire:
// its own small pulse is followed to its end, not only the net's highest.
TEST(VictimSolver, FollowsAQuietReceiver)
{
    Net net;
    net.driver_ohms = 50;
    net.add(net.add(0, 1000, 2 * ff), 1000, 2 * ff);
    net.couple(2, 6 * ff);
    const auto pulses = net.noise(5 * ps);
    EXPECT_LT(pulses[0].peak, 0.05 * pulses[2].peak);
    near_rel(area(pulses[0]), 6 * ff * 50, 0.02);
    EXPECT_LT(pulses[0].volts[pulses[0].volts.size() - 2], 0.02 * pulses[0].peak);
}

// Reading a pulse from where it was read last gives what a search from the
// start does: at its samples, between, outside, near each other and far apart.
TEST(VictimSolver, PulseReadFromAPlace)
{
    Net net;
    net.add(0, 1000, 5 * ff);
    net.couple(1, 6 * ff);
    const auto pulses = net.noise(20 * ps);
    const auto &pulse = pulses[1];
    std::vector<double> asked{-1 * ps, 2 * pulse.times.back()};
    for (std::size_t i = 0; i < pulse.times.size(); ++i)
    {
        asked.push_back(pulse.times[i]);
        if (i > 0)
            asked.push_back((pulse.times[i - 1] + pulse.times[i]) / 2);
    }
    const auto by_hand = [&](double t)
    {
        for (std::size_t i = 1; i < pulse.times.size(); ++i)
            if (t >= pulse.times[i - 1] && t < pulse.times[i])
                return pulse.volts[i - 1] + (pulse.volts[i] - pulse.volts[i - 1]) * (t - pulse.times[i - 1]) / (pulse.times[i] - pulse.times[i - 1]);
        return 0.0;
    };
    for (const double from : asked)
        for (const double t : asked)
        {
            std::size_t place = 1000;
            pulse.at(from, place);
            EXPECT_EQ(pulse.at(t, place), by_hand(t));
            EXPECT_EQ(pulse.at(t), by_hand(t));
        }
    std::size_t place = 0;
    EXPECT_EQ(sta::si::Pulse{}.at(0, place), 0);
    EXPECT_EQ(pulse.at(std::numeric_limits<double>::quiet_NaN()), 0);
}

// Two halves in parallel are the resistor, and a 0-ohm one joins its nodes.
TEST(VictimSolver, ParallelAndZeroResistors)
{
    Net one;
    one.add(0, 500, 3 * ff);
    one.couple(1, 2 * ff);
    Net two = one;
    two.ohms[0] = 1000;
    two.join(0, 1, 1000);
    near_rel(two.noise(20 * ps)[1].peak, one.noise(20 * ps)[1].peak, 1e-6);

    Net shorted = one;
    const std::uint32_t end = shorted.add(1, 0, 0);
    const auto pulses = shorted.noise(20 * ps);
    EXPECT_EQ(pulses[end].volts, pulses[1].volts);
    near_rel(pulses[end].peak, one.noise(20 * ps)[1].peak, 1e-9);
}

// An ideal driver holds its own node, and the wire's resistance still lets
// noise in further out; without any there is none.
TEST(VictimSolver, IdealDriver)
{
    Net net;
    net.add(0, 1000, 6 * ff);
    net.couple(1, 4 * ff);
    net.driver_ohms = 0;
    const auto pulses = net.noise(10 * ps);
    EXPECT_EQ(pulses[0].peak, 0);
    EXPECT_EQ(pulses[0].width(), 0);
    near_rel(pulses[1].peak, lumped_pulse(1000, 4 * ff, 6 * ff, 10 * ps).peak, 0.002);

    // Injected at the driver, it goes no further.
    Net near = net;
    near.couple(0, 4 * ff);
    near.couplings.erase(near.couplings.begin());
    EXPECT_TRUE(near.noise(10 * ps)[1].times.empty());

    Net lumped;
    lumped.couple(0, 4 * ff);
    lumped.driver_ohms = 0;
    const Pulse none = lumped.noise(10 * ps).front();
    EXPECT_EQ(none.peak, 0);
    EXPECT_EQ(none.at(5 * ps), 0);
}

// Networks no wire has: tiny and huge resistances, nodes without
// capacitance, ramps far faster or slower than the net, cut-off parts.
TEST(VictimSolver, ExtremeNetworks)
{
    std::mt19937 random(9);
    const auto log_uniform = [&](double low, double high) { return low * std::pow(high / low, std::uniform_real_distribution<>(0, 1)(random)); };
    const auto one_in = [&](int n) { return std::uniform_int_distribution<>(1, n)(random) == 1; };
    const auto below = [&](std::uint32_t n) { return std::uniform_int_distribution<std::uint32_t>(0, n - 1)(random); };
    for (int i = 0; i < 3000; ++i)
    {
        SCOPED_TRACE(i);
        const auto resistor = [&] { return one_in(8) ? 0 : one_in(7) ? log_uniform(1e-9, 1) : one_in(6) ? log_uniform(1e5, 1e12) : log_uniform(1, 1e4); };
        Net net;
        net.driver_ohms = one_in(10) ? 0 : log_uniform(1, 1e7);
        const std::uint32_t nodes = 1 + below(20);
        while (net.nodes < nodes)
            net.add(below(net.nodes), resistor(), one_in(5) ? 0 : log_uniform(1e-22, 1e-13));
        for (std::uint32_t k = below(5); k-- > 0;)
            net.join(below(nodes), below(nodes), resistor());
        for (int k = 0; k < 2; ++k)
            net.couple(below(nodes), log_uniform(1e-19, 1e-14));
        for (const Pulse &p : net.noise(one_in(8) ? 0 : log_uniform(1e-15, 1e-6)))
        {
            EXPECT_GE(p.peak, 0);
            EXPECT_LE(p.peak, 1.001);
            EXPECT_TRUE(std::isfinite(p.width()));
            EXPECT_TRUE(std::ranges::all_of(p.volts, [](double v) { return std::isfinite(v); }));
            EXPECT_TRUE(std::ranges::adjacent_find(p.times, std::greater_equal<>()) == p.times.end());
        }
    }
}

// Aggressors add up, and don't depend on what was solved before.
TEST(VictimSolver, AggressorsAddUp)
{
    Net net;
    net.add(net.add(0, 800, 3 * ff), 900, 4 * ff);
    net.couple(1, 2 * ff);
    net.couple(2, 5 * ff);
    const auto solver = VictimSolver::of(net.victim());
    ASSERT_TRUE(solver);
    const std::vector<std::uint32_t> receiver{2};
    const std::span<const Injection> all(net.couplings);
    const Pulse near = solver->noise(all.first(1), 15 * ps, receiver)->front();
    const Pulse far = solver->noise(all.last(1), 15 * ps, receiver)->front();
    const Pulse both = solver->noise(all, 15 * ps, receiver)->front();
    for (double t = 0; t < 100 * ps; t += ps)
        EXPECT_NEAR(both.at(t), near.at(t) + far.at(t), 0.01 * both.peak);
    EXPECT_EQ(solver->noise(all.first(1), 15 * ps, receiver)->front().volts, near.volts);
    // Outside its samples a pulse is over.
    EXPECT_EQ(both.at(-ps), 0);
    EXPECT_EQ(both.at(1), 0);
}

TEST(VictimSolver, Errors)
{
    Net net;
    net.add(0, 500, 3 * ff);
    net.couple(1, 2 * ff);
    const auto id = [](const auto &result) { return result ? std::string() : result.error().id; };
    Victim bad = net.victim();
    bad.driver_ohms = -1;
    EXPECT_EQ(id(VictimSolver::of(bad)), "STA-PAR-001");
    bad.driver_ohms = std::nan("");
    EXPECT_EQ(id(VictimSolver::of(bad)), "STA-PAR-001");
    bad = net.victim();
    bad.driver = 9;
    EXPECT_EQ(id(VictimSolver::of(bad)), "STA-PAR-001");
    bad = net.victim();
    bad.caps = bad.caps.first(1);
    EXPECT_EQ(id(VictimSolver::of(bad)), "STA-PAR-001");

    // Node 2 has no resistor: nothing coupled there reaches the driver.
    net.caps.push_back(3 * ff);
    ++net.nodes;
    const auto solver = VictimSolver::of(net.victim());
    ASSERT_TRUE(solver);
    const std::vector<std::uint32_t> far{1}, cut{2}, out{3};
    const std::vector<Injection> on_cut{{2, 3 * ff}}, outside{{3, ff}}, too_much{{1, 9 * ff}}, negative{{1, -ff}};
    EXPECT_EQ(solver->noise(on_cut, ps, far)->front().peak, 0);
    EXPECT_EQ(id(solver->noise(net.couplings, ps, cut)), "STA-SI-001");
    EXPECT_EQ(id(solver->noise(net.couplings, ps, out)), "STA-SI-001");
    EXPECT_EQ(id(solver->noise(outside, ps, far)), "STA-SI-001");
    EXPECT_EQ(id(solver->noise(too_much, ps, far)), "STA-SI-001");
    EXPECT_EQ(id(solver->noise(negative, ps, far)), "STA-SI-001");
    EXPECT_EQ(id(solver->noise(net.couplings, -ps, far)), "STA-SI-001");
    EXPECT_EQ(id(solver->noise(net.couplings, std::nan(""), far)), "STA-SI-001");
}

// STA_BENCH=1: the time per aggressor, on nets of several sizes.
TEST(VictimSolver, BenchNets)
{
    if (!std::getenv("STA_BENCH"))
        GTEST_SKIP() << "set STA_BENCH=1";
    std::mt19937 random(3);
    for (std::uint32_t nodes : {5u, 20u, 60u, 300u})
        for (bool loop : {false, true})
        {
            std::vector<Net> nets;
            std::vector<double> ramps;
            for (int i = 0; i < 200; ++i)
            {
                nets.push_back(random_tree(random, nodes));
                ramps.push_back(random_ramp(random));
                if (loop)
                    nets.back().join(0, nodes - 1, 100);
            }
            const std::vector<std::uint32_t> receiver{nodes - 1};
            std::size_t steps = 0;
            const auto start = std::chrono::steady_clock::now();
            for (std::size_t i = 0; i < nets.size(); ++i)
                steps += VictimSolver::of(nets[i].victim())->noise(nets[i].couplings, ramps[i], receiver)->front().times.size();
            const std::chrono::duration<double, std::micro> took = std::chrono::steady_clock::now() - start;
            std::cout << nodes << (loop ? " nodes with a loop: " : " nodes: ") << took.count() / nets.size() << " us, " << steps / nets.size()
                      << " steps\n";
        }
}
