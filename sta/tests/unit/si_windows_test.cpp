// When nets switch, and when an aggressor may switch with a victim (STA-120).

#include "si/windows.hpp"
#include "search_fixture.hpp"

#include <algorithm>
#include <gtest/gtest.h>

using namespace sta;
using namespace sta::test;
using namespace sta::si;

namespace
{
    struct Fixture : Clocks
    {
        using Clocks::Clocks;

        Windows windows(const WindowOptions &options = {})
        {
            le::ext::ReadView view = session.read();
            auto result = engine->arrivals(view, scenario);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return Windows(view.root(), *result, options);
        }
        Index net(std::string_view name) const
        {
            const Index n = netlist->find_net(name);
            EXPECT_NE(n, sta::netlist::none) << name;
            return n;
        }
        std::vector<SwitchingWindow> between(const Windows &w, std::string_view victim, std::string_view aggressor, int rf = rise, int other = rise) const
        {
            return w.between(w.switching(net(victim), rf), w.switching(net(aggressor), other));
        }
    };

    bool any_time(const std::vector<SwitchingWindow> &w) { return w.size() == 1 && w[0].first == -HUGE_VAL && w[0].last == HUGE_VAL; }

    bool inside(const std::vector<SwitchingWindow> &windows, double t, double slack)
    {
        return std::ranges::any_of(windows,
                                   [&](const SwitchingWindow &w)
                                   {
                                       const double k = w.period > 0 ? std::ceil((w.first - slack - t) / w.period) * w.period : 0;
                                       return t + k <= w.last + slack && t + k >= w.first - slack;
                                   });
    }

    const char *const clk_a = "create_clock -name clk_a -period 1.0 [get_ports clk_a]";
    const char *const clk_b = "create_clock -name clk_b -period 1.5 -waveform {0 0.6} [get_ports clk_b]";
}

// From the ramp's start, not the delay threshold, and as wide as the input delay.
TEST(CrosstalkWindows, FollowsArrivals)
{
    Fixture f("chain");
    f.sdc({"create_clock -name v -period 10", "set_input_delay -min 1 -clock v [get_ports in]", "set_input_delay -max 3 -clock v [get_ports in]",
           "set_input_transition 0.1 [get_ports in]"});
    const Windows w = f.windows();
    const auto in = w.switching(f.net("in"), rise);
    ASSERT_EQ(in.ranges.size(), 1u);
    EXPECT_FALSE(in.any_time);
    EXPECT_LT(in.ranges[0].first, 1 * ns);
    EXPECT_GT(in.ranges[0].first, 0.85 * ns);
    EXPECT_NEAR(in.ranges[0].last - in.ranges[0].first, 2 * ns, 1e-15);

    const auto n1 = w.switching(f.net("n1"), fall), n3 = w.switching(f.net("n3"), fall);
    ASSERT_EQ(n1.ranges.size(), 1u);
    ASSERT_EQ(n3.ranges.size(), 1u);
    const auto windows = w.between(n1, n3);
    ASSERT_EQ(windows.size(), 1u);
    EXPECT_EQ(windows[0].period, 10 * ns);
    const double width = (n1.ranges[0].last - n1.ranges[0].first) + (n3.ranges[0].last - n3.ranges[0].first);
    EXPECT_NEAR(windows[0].last - windows[0].first, width, 1e-15);
    EXPECT_TRUE(inside(windows, n3.ranges[0].first - n1.ranges[0].last, 1e-15));
    EXPECT_TRUE(inside(windows, n3.ranges[0].last - n1.ranges[0].first, 1e-15));
    EXPECT_FALSE(inside(windows, 5 * ns, 1e-15));
}

// Every pair of cycles of the two clocks, one by one.
TEST(CrosstalkWindows, EveryPairOfCycles)
{
    Fixture f("multiclock");
    f.sdc({clk_a, clk_b, "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    const Windows w = f.windows();
    const auto &clocks = w.arrivals().clocks().network().clocks();
    for (const auto &[victim, aggressor] : {std::pair{"qa", "qb"}, {"qb", "qa"}, {"qm", "qb"}, {"qa", "qm"}})
        for (int rf : {rise, fall})
        {
            SCOPED_TRACE(std::string(victim) + " " + aggressor + " " + std::to_string(rf));
            const auto v = w.switching(f.net(victim), rf), a = w.switching(f.net(aggressor), rf);
            ASSERT_FALSE(v.ranges.empty());
            ASSERT_FALSE(a.ranges.empty());
            const auto windows = w.between(v, a);
            ASSERT_FALSE(any_time(windows));
            std::vector<std::pair<double, double>> each;
            for (const SwitchingRange &x : v.ranges)
                for (const SwitchingRange &y : a.ranges)
                    for (int i = -12; i <= 12; ++i)
                        for (int j = -12; j <= 12; ++j)
                        {
                            const auto &vc = clocks[static_cast<std::size_t>(x.clock)], &ac = clocks[static_cast<std::size_t>(y.clock)];
                            const double apart = ac.waveform[static_cast<std::size_t>(y.edge)] + j * ac.period - vc.waveform[static_cast<std::size_t>(x.edge)] - i * vc.period;
                            each.emplace_back(apart + y.first - x.last, apart + y.last - x.first);
                        }
            for (const auto &[first, last] : each)
            {
                EXPECT_TRUE(inside(windows, first, 1e-15));
                EXPECT_TRUE(inside(windows, last, 1e-15));
            }
            for (double t = -1.5 * ns; t < 1.5 * ns; t += 0.0101 * ns)
            {
                const bool one = std::ranges::any_of(each, [&](const auto &e) { return t >= e.first && t <= e.second; });
                EXPECT_EQ(inside(windows, t, 0), one) << t;
            }
        }
}

TEST(CrosstalkWindows, ClockGroups)
{
    struct Case
    {
        const char *groups;
        bool never, any;
    };
    for (const Case &c : {Case{"set_clock_groups -asynchronous -group clk_a -group clk_b", false, true},
                          Case{"set_clock_groups -asynchronous -allow_paths -group clk_a -group clk_b", false, true},
                          Case{"set_clock_groups -logically_exclusive -group clk_a -group clk_b", false, false},
                          Case{"set_clock_groups -physically_exclusive -group clk_a -group clk_b", true, false},
                          Case{"set_clock_groups -physically_exclusive -group clk_a", true, false}})
    {
        SCOPED_TRACE(c.groups);
        Fixture f("multiclock");
        f.sdc({clk_a, clk_b, c.groups});
        const Windows timed = f.windows(), infinite = f.windows({.infinite = true});
        EXPECT_EQ(f.between(timed, "qa", "qb").empty(), c.never);
        EXPECT_EQ(any_time(f.between(timed, "qa", "qb")), c.any);
        EXPECT_EQ(f.between(infinite, "qa", "qb").empty(), c.never);
        EXPECT_EQ(any_time(f.between(infinite, "qa", "qb")), !c.never);
        // One clock with itself is never apart.
        EXPECT_FALSE(f.between(timed, "qa", "qa").empty());
    }
}

// Clocks whose periods have no common multiple within the limit.
TEST(CrosstalkWindows, PeriodsWithoutACommonMultiple)
{
    Fixture f("multiclock");
    f.sdc({clk_a, "create_clock -name clk_b -period 1.0007 [get_ports clk_b]"});
    EXPECT_TRUE(any_time(f.between(f.windows({.edge_limit = 100}), "qa", "qb")));
    const auto timed = f.between(f.windows({.edge_limit = 100000}), "qa", "qb");
    ASSERT_FALSE(timed.empty());
    EXPECT_NEAR(timed[0].period, 0.0001 * ns, 1e-18);
}

TEST(CrosstalkWindows, ConstantsAndUnknownTimes)
{
    Fixture f("multiclock");
    f.sdc({clk_a, clk_b, "set_input_delay 0.1 -clock clk_a [get_ports d]", "set_case_analysis 0 [get_ports sel]"});
    const Windows w = f.windows();
    EXPECT_TRUE(w.switching(f.net("sel"), rise).never());
    EXPECT_TRUE(f.between(w, "sel", "qa").empty());
    EXPECT_TRUE(f.between(w, "qa", "sel").empty());
    // An ideal clock network has no arrivals; a propagated one does.
    EXPECT_TRUE(w.switching(f.net("mux_ck"), rise).any_time);
    f.sdc({"set_propagated_clock [all_clocks]"});
    const auto ck = f.windows().switching(f.net("mux_ck"), rise);
    EXPECT_FALSE(ck.any_time);
    EXPECT_FALSE(ck.ranges.empty());

    Fixture g("chain");
    const Windows none = g.windows();
    EXPECT_TRUE(none.switching(g.net("in"), rise).any_time);
    EXPECT_TRUE(any_time(g.between(none, "n1", "n3")));
}
