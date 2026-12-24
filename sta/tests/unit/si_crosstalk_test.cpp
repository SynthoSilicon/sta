// Crosstalk in a scenario's timing (STA-122): deltas on net edges from the
// neighbours' coupling, the passes until they settle, and what turns them on
// and off.

#include "model/analysis.hpp"
#include "search_fixture.hpp"
#include "si/crosstalk.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

using namespace sta;
using namespace sta::test;
using namespace sta::si;
using sta::graph::EdgeId;
using sta::graph::VertexId;

namespace
{
    // Two rows of inverters: a -> v -> ya and b -> g -> yb, with v and g
    // coupled over some wire.
    const char *const two_rows = "module rows (a, b, ya, yb);\n  input a, b;\n  output ya, yb;\n  wire v, g;\n"
                                 "  INV_X1 u1 (.A(a), .Z(v));\n  INV_X1 u2 (.A(v), .Z(ya));\n"
                                 "  INV_X1 w1 (.A(b), .Z(g));\n  INV_X1 w2 (.A(g), .Z(yb));\nendmodule\n";

    struct Rows : Clocks
    {
        le::RcCornerId corner;

        explicit Rows(bool known = true) : Clocks("rows", two_rows)
        {
            corner = *session.write("corner").create_rc_corner({.name = "typ"});
            const auto g = known ? wire("g", "w1/Z", "w2/A", {}, 0) : le::NetParasiticsId{};
            wire("v", "u1/Z", "u2/A", g, 6);
            sdc({"create_clock -name c -period 10", "set_input_transition 0.05 [get_ports {a b}]"});
            at(1, 1);
        }

        le::NetParasiticsId wire(const char *net, const char *from, const char *to, le::NetParasiticsId other, double coupling)
        {
            le::ext::WriteView view = session.write("extract");
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t x = rc.add_node(), y = rc.add_node();
            rc.add_pin(x, netlist->pin_occurrence(netlist->find_pin(from)));
            rc.add_pin(y, netlist->pin_occurrence(netlist->find_pin(to)));
            rc.add_resistor(x, y, 400);
            rc.add_capacitor(x, 0.003 * pf);
            rc.add_capacitor(y, 0.003 * pf);
            if (coupling > 0)
                rc.add_coupling(y, other, 0, coupling * 0.001 * pf);
            const auto made = rc.create(view, corner, netlist->net_occurrence(netlist->find_net(net)), "mock");
            EXPECT_TRUE(made);
            return *made;
        }

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(model::set_option(view, name, value));
        }
        // When the two rows' inputs switch.
        void at(double a, double b)
        {
            sdc({std::format("set_input_delay {} -clock c [get_ports a]", a).c_str(), std::format("set_input_delay {} -clock c [get_ports b]", b).c_str()});
        }
        std::shared_ptr<const Arrivals> data()
        {
            const le::ext::ReadView view = session.read();
            const auto result = engine->arrivals(view, scenario);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return *result;
        }
        std::shared_ptr<const DelayCalc> delays() { return data()->clocks().delays_ptr(); }
        static EdgeId edge(const DelayCalc &d, const char *to)
        {
            const auto &graph = d.graph();
            return graph.in_edges(graph.vertex(graph.netlist().find_pin(to), false)).front();
        }
        CrosstalkDelta delta(const char *to)
        {
            const auto d = delays();
            const CrosstalkDelta *found = d->crosstalk(edge(*d, to));
            return found ? *found : CrosstalkDelta{};
        }
        double arrival(const char *pin, int mm, int rf)
        {
            const auto a = data();
            const VertexId v = a->graph().vertex(a->graph().netlist().find_pin(pin), false);
            const auto here = a->at(v);
            return here.empty() ? -1 : here.front().v[mm][rf];
        }
    };

    bool none(const CrosstalkDelta &d)
    {
        return std::ranges::all_of(std::span(&d.delay[0][0], 4), [](double x) { return x == 0; }) &&
               std::ranges::all_of(std::span(&d.slew[0][0], 4), [](double x) { return x == 0; });
    }
}

TEST(Crosstalk, LaterAndEarlier)
{
    Rows f;
    const auto quiet = f.delays();
    EXPECT_FALSE(quiet->crosstalk_ptr());
    const double before[2][2] = {{f.arrival("ya", early, rise), f.arrival("ya", early, fall)}, {f.arrival("ya", late, rise), f.arrival("ya", late, fall)}};
    f.option("si_enabled", "1");
    const auto noisy = f.delays();
    for (const char *to : {"u2/A", "w2/A"})
    {
        const EdgeId e = Rows::edge(*noisy, to);
        const CrosstalkDelta d = f.delta(to);
        for (int rf : {rise, fall})
        {
            EXPECT_GT(d.delay[late][rf], 1e-12);
            EXPECT_LT(d.delay[early][rf], -1e-12);
            EXPECT_GE(d.slew[late][rf], 0);
            EXPECT_LE(d.slew[early][rf], 0);
            for (int mm : {early, late})
                EXPECT_NEAR(noisy->edge(e).delay[mm][rf][rf], quiet->edge(e).delay[mm][rf][rf] + d.delay[mm][rf], 1e-18);
        }
        // Cells have none.
        EXPECT_FALSE(noisy->crosstalk(noisy->graph().in_edges(noisy->graph().edges()[e].from).front()));
    }
    for (int rf : {rise, fall})
    {
        EXPECT_LT(f.arrival("ya", early, rf), before[early][rf]);
        EXPECT_GT(f.arrival("ya", late, rf), before[late][rf]);
    }
    f.option("si_enabled", "0");
    for (int mm : {early, late})
        for (int rf : {rise, fall})
            EXPECT_EQ(f.arrival("ya", mm, rf), before[mm][rf]);
    EXPECT_EQ(f.engine->worked(f.scenario).passes, 0);
}

// Neighbours that switch at other times do nothing, unless told to be at any time.
TEST(Crosstalk, OnlyWhenBothMaySwitch)
{
    Rows f;
    f.option("si_enabled", "1");
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.at(1, 3);
    EXPECT_TRUE(none(f.delta("u2/A")));
    f.option("si_infinite_windows", "1");
    EXPECT_FALSE(none(f.delta("u2/A")));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_TRUE(none(f.delta("u2/A")));
    // A whole number of periods later is the same time.
    f.at(1, 11);
    EXPECT_FALSE(none(f.delta("u2/A")));
}

// A scenario can have crosstalk alone, and what the user excludes is left out one way.
TEST(Crosstalk, ScenarioAndExclusions)
{
    Rows f;
    {
        le::ext::WriteView view = f.session.write("scenario");
        ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.si = true}));
    }
    const CrosstalkDelta all = f.delta("u2/A");
    EXPECT_FALSE(none(all));
    const auto net = [&](const char *name) { return std::vector{f.netlist->net_occurrence(f.netlist->find_net(name))}; };
    ASSERT_TRUE(f.session.write("exclusion").create_sta_si_exclusion({.scenario = f.scenario, .victims = net("v"), .aggressors = net("g")}));
    EXPECT_TRUE(none(f.delta("u2/A")));
    EXPECT_FALSE(none(f.delta("w2/A")));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(f.delta("u2/A").delay[late][rise], all.delay[late][rise]);
}

// Constants and clocks that are never both there.
TEST(Crosstalk, NeighboursThatNeverSwitchTogether)
{
    Rows f;
    f.option("si_enabled", "1");
    f.sdc({"set_case_analysis 0 [get_ports b]"});
    EXPECT_TRUE(none(f.delta("u2/A")));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.sdc({"create_clock -name d -period 7", "set_input_delay 1 -clock d [get_ports b]"});
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.sdc({"set_clock_groups -logically_exclusive -group c -group d"});
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.sdc({"set_clock_groups -physically_exclusive -group c -group d"});
    EXPECT_TRUE(none(f.delta("u2/A")));
}

// Before routing an estimate gives a coupling total: every neighbour at once, at any time.
TEST(Crosstalk, UnknownNeighbours)
{
    Rows f(false);
    f.option("si_enabled", "1");
    f.at(1, 3);
    const CrosstalkDelta d = f.delta("u2/A");
    EXPECT_GT(d.delay[late][rise], 0);
    EXPECT_LT(d.delay[early][rise], 0);
    EXPECT_TRUE(none(f.delta("w2/A")));
}

// The coupling factor stands in for crosstalk, so it doesn't count with it.
TEST(Crosstalk, CouplingFactorOnlyWithout)
{
    Rows f;
    const double plain = f.arrival("ya", late, rise);
    f.option("coupling_cap_factor", "2");
    EXPECT_GT(f.arrival("ya", late, rise), plain);
    f.option("si_enabled", "1");
    const double with = f.arrival("ya", late, rise);
    f.option("coupling_cap_factor", "1");
    EXPECT_EQ(f.arrival("ya", late, rise), with);
}

// set_timing_derate: -static leaves the deltas alone and -dynamic is theirs.
TEST(Crosstalk, Derates)
{
    Rows f;
    f.option("si_enabled", "1");
    const auto delay = [&](PathUse use = PathUse::data)
    {
        const auto a = f.data();
        const DelayCalc &d = *a->clocks().delays_ptr();
        const EdgeId e = Rows::edge(d, "u2/A");
        return std::pair(a->clocks().derates().delay(d, e, late, rise, rise, use), a->clocks().derates().crosstalk(d, e, late, rise, use));
    };
    const auto [all, noise] = delay();
    ASSERT_GT(noise, 0);
    f.sdc({"set_timing_derate -late -dynamic 2"});
    EXPECT_NEAR(delay().first, all + noise, 1e-18);
    EXPECT_NEAR(delay().second, 2 * noise, 1e-18);
    f.sdc({"set_timing_derate -late -static 1.5"});
    EXPECT_NEAR(delay().first, 1.5 * (all - noise) + 2 * noise, 1e-18);
    STA_DELETE(f, derate, derates, all_objects);
    f.sdc({"set_timing_derate -late 1.5"});
    EXPECT_NEAR(delay().first, 1.5 * all, 1e-18);
    EXPECT_NEAR(delay().second, 1.5 * noise, 1e-18);
}

// Each pass starts from the last one's windows, until nothing moves.
TEST(Crosstalk, PassesUntilSettled)
{
    Rows f;
    f.option("si_enabled", "1");
    f.option("si_max_iterations", "1");
    f.data();
    EXPECT_EQ(f.engine->worked(f.scenario).passes, 1);
    f.option("si_max_iterations", "50");
    const double settled = f.arrival("ya", late, rise);
    const int passes = f.engine->worked(f.scenario).passes;
    EXPECT_GE(passes, 2);
    EXPECT_LT(passes, 20);
    f.option("si_max_iterations", std::to_string(passes).c_str());
    EXPECT_EQ(f.arrival("ya", late, rise), settled);
    // No coupling that counts: the first pass changes nothing, so it is the last.
    f.option("si_min_coupling_ratio", "1");
    f.data();
    EXPECT_EQ(f.engine->worked(f.scenario).passes, 1);
}

// What a report shows behind a delta is what timing used.
TEST(Crosstalk, Detail)
{
    Rows f;
    const auto quiet = f.data();
    const le::ext::ReadView view = f.session.read();
    const auto rc = *f.engine->parasitics(view);
    const Exclusions exclusions;
    const CrosstalkCalculator calculator(view.root(), quiet, *rc, exclusions, {});
    const EdgeId e = Rows::edge(*quiet->clocks().delays_ptr(), "u2/A");
    const auto deltas = calculator.net(f.netlist->find_net("v"));
    ASSERT_TRUE(deltas);
    ASSERT_EQ(deltas->size(), 1u);
    for (int mm : {early, late})
        for (int rf : {rise, fall})
        {
            const auto d = calculator.detail(e, mm, rf);
            ASSERT_TRUE(d);
            ASSERT_EQ(d->aggressors.size(), 1u);
            EXPECT_EQ(d->aggressors[0].from.net, f.netlist->find_net("g"));
            EXPECT_NEAR(d->aggressors[0].from.farads, 0.006 * pf, 1e-24);
            EXPECT_EQ(d->aggressors[0].swing, 1);
            EXPECT_GT(d->driver_ohms, 100);
            EXPECT_GT(d->pulses.at(0).peak, 0.01);
            EXPECT_EQ(d->delta.delay, deltas->front().delay[mm][rf]);
            EXPECT_EQ(d->delta.slew, deltas->front().slew[mm][rf]);
        }
}
