// Nets between two voltages (plan §5.11.4): where a load's thresholds are in its driver's swing.

#include "current_library.hpp"
#include "delaycalc/ceff.hpp"
#include "graph/timing_graph.hpp"
#include "report/delay_calculation.hpp"
#include "report/supplies.hpp"
#include "rows_fixture.hpp"
#include "si/delta.hpp"
#include "sta/timing.hpp"
#include "upf_lines.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace sta;
using namespace sta::test;
using namespace sta::delaycalc;

namespace
{
    // The rows' second inverter (u2, an X5) has a supply of its own, VDD_B. Its library, `high`, is
    // the only one with X5, so its voltage changes nothing but the nets between the two.
    struct TwoSupplies : Rows
    {
        explicit TwoSupplies(bool wired = true, const std::function<std::string(const std::string &)> &with = {}) : Rows(true, texts(with))
        {
            option("inc_full_threshold", "1");
            swap("u2", "INV_X5");
            upf_lines(*this, {"create_power_domain PD -include_scope", "create_supply_net VDD", "create_supply_net VDD_B", "create_supply_net VSS",
                              "set_domain_supply_net PD -primary_power_net VDD -primary_ground_net VSS", "connect_supply_net VDD_B -pins {u2/VDD}"});
            if (!wired)
                return;
            volts("VDD", 0.9);
        }
        static std::vector<std::string> texts(const std::function<std::string(const std::string &)> &with)
        {
            std::string high = sized_library("high", "X5", 1);
            const std::string supply = "voltage_map (VDD, 0.9)";
            high.replace(high.find(supply), supply.size(), "voltage_map (VDD, 1.2)");
            std::vector<std::string> out{high};
            if (with)
                for (std::string &text : out)
                    text = with(text);
            return out;
        }
        void volts(const std::string &supply, double value)
        {
            le::ext::WriteView view = session.write("volts");
            const le::StaCornerId corner = view.root().get_sta_scenario(scenario)->corner;
            for (const auto id : view.root().get_sta_corner_supply_voltages(corner))
                if (view.root().get_sta_supply_voltage(id)->name == supply)
                {
                    ASSERT_TRUE(view.update_sta_supply_voltage(id, {.voltage = value}));
                    return;
                }
            ASSERT_TRUE(view.create_sta_supply_voltage({.corner = corner, .name = supply, .voltage = value}));
        }
        void undo() { ASSERT_TRUE(session.write().undo()); }
        // Delays, slews and crosstalk of the net edge into u2, and the late arrival at the end.
        static std::vector<double> seen(Engine &engine, const le::ext::ReadView &view, le::StaScenarioId scenario)
        {
            std::vector<double> out;
            const auto delays = engine.delay_calc(view, scenario);
            EXPECT_TRUE(delays) << (delays ? "" : delays.error().text);
            if (!delays)
                return out;
            const EdgeId e = edge(**delays, "u2/A");
            const CrosstalkDelta *noise = (*delays)->crosstalk(e);
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                {
                    out.push_back((*delays)->edge(e).delay[mm][rf][rf]);
                    out.push_back((*delays)->edge(e).slew[mm][rf][rf]);
                    out.push_back(noise ? noise->delay[mm][rf] : 0);
                    out.push_back(noise ? noise->slew[mm][rf] : 0);
                    out.push_back((*delays)->slew((*delays)->graph().vertex((*delays)->graph().netlist().find_pin("u2/Z"), true), mm, rf));
                    out.push_back((*delays)->slew((*delays)->graph().vertex((*delays)->graph().netlist().find_pin("u1/Z"), true), mm, rf));
                }
            return out;
        }
        // Those, which an engine that starts from nothing has to give too.
        std::vector<double> see()
        {
            const le::ext::ReadView view = session.read();
            const auto out = seen(*engine, view, scenario);
            Engine fresh(ctx.other("liberty").value());
            EXPECT_EQ(out, seen(fresh, view, scenario));
            return out;
        }
    };
}

TEST(NetCrossings, FractionsByHand)
{
    Thresholds t;
    t.input[rise] = 0.4;
    t.derive();
    const auto plain = load_fractions(t, rise);
    EXPECT_DOUBLE_EQ(plain.delay, 0.4);
    EXPECT_DOUBLE_EQ(plain.swing, 1);
    // A load at 0.72 V behind a driver at 0.9 V.
    const graph::NetCrossing down{.edge = 0, .offset = 0, .ratio = 0.8};
    const auto r = load_fractions(t, rise, &down), f = load_fractions(t, fall, &down);
    EXPECT_NEAR(r.delay, 0.32, 1e-12);
    EXPECT_NEAR(r.lower, 0.16, 1e-12);
    EXPECT_NEAR(r.upper, 0.64, 1e-12);
    EXPECT_NEAR(r.swing, 0.8, 1e-12);
    EXPECT_NEAR(f.delay, 1 - 0.5 * 0.8, 1e-12);
    EXPECT_NEAR(f.lower, 1 - 0.8 * 0.8, 1e-12);
    EXPECT_NEAR(f.upper, 1 - 0.2 * 0.8, 1e-12);
    // Of a ramp of 100 ps the load sees one over 0.8 of the swing: 80 ps.
    const WireTiming w = wire_timing({}, 100e-12, 0.5, r);
    EXPECT_NEAR(w.delay, -18e-12, 1e-24);
    EXPECT_NEAR(w.slew, 80e-12, 1e-24);
    const WireTiming small = wire_timing(WireModel::elmore(1e-18), 100e-12, 0.5, r);
    EXPECT_NEAR(small.delay, -18e-12, 1e-16);
    EXPECT_NEAR(small.slew, 80e-12, 1e-16);
    // A load whose upper threshold the driver doesn't reach is measured short of the end.
    const graph::NetCrossing up{.edge = 0, .offset = 0, .ratio = 1.5};
    EXPECT_DOUBLE_EQ(load_fractions(t, rise, &up).upper, 0.95);
    EXPECT_DOUBLE_EQ(load_fractions(t, fall, &up).lower, 1 - 0.95);
    EXPECT_NEAR(wire_timing(WireModel::elmore(1e-18), 100e-12, 0.5, load_fractions(t, rise, &up)).slew, 150e-12, 1e-16);
    EXPECT_TRUE(switches(t, rise, up));
    EXPECT_TRUE(switches(t, fall, up));
    // At twice the voltage a threshold of half of it is never passed; one of 0.4 is.
    const graph::NetCrossing twice{.edge = 0, .offset = 0, .ratio = 2};
    EXPECT_TRUE(switches(t, rise, twice));
    EXPECT_FALSE(switches(t, fall, twice));
    // Other grounds: 0.1 to 0.9 V into 0 to 0.8 V.
    const graph::NetCrossing shifted{.edge = 0, .offset = -0.125, .ratio = 1};
    EXPECT_NEAR(load_fractions(t, rise, &shifted).delay, 0.275, 1e-12);
    EXPECT_NEAR(load_fractions(t, fall, &shifted).delay, 0.625, 1e-12);
}

TEST(NetCrossings, ReceiverAtAHigherVoltage)
{
    TwoSupplies f;
    const auto before = f.delays();
    const EdgeId e = Rows::edge(*before, "u2/A");
    const double delay[2] = {before->edge(e).delay[late][rise][rise], before->edge(e).delay[late][fall][fall]};
    EXPECT_FALSE(before->crossing(e, late)) << "VDD_B isn't known";
    f.volts("VDD_B", 1.2);
    const auto after = f.delays();
    const graph::NetCrossing *crossing = after->crossing(e, late);
    ASSERT_TRUE(crossing);
    EXPECT_NEAR(crossing->ratio, 1.2 / 0.9, 1e-12);
    EXPECT_EQ(crossing->offset, 0);
    // It passes a higher voltage: later when rising, earlier when falling.
    EXPECT_GT(after->edge(e).delay[late][rise][rise], delay[rise] + 1e-12);
    EXPECT_LT(after->edge(e).delay[late][fall][fall], delay[fall] - 1e-12);
    EXPECT_FALSE(after->crossing(Rows::edge(*after, "w2/A"), late));
    {
        const auto &n = after->graph().netlist();
        const auto text = report::delay_calculation(*after, n.find_pin("u1/Z"), n.find_pin("u2/A"), {});
        ASSERT_TRUE(text);
        EXPECT_NE(text->find("its delay threshold is at 66.7% of the driver's swing"), std::string::npos) << *text;
    }
}

// Nothing of the net or its cells changes, only where the load measures it.
TEST(NetCrossings, FollowEachThingTheyDependOn)
{
    for (const bool currents : {false, true})
        for (const char *crosstalk : {"0", "1"})
        {
            SCOPED_TRACE(std::string(currents ? "currents " : "tables ") + crosstalk);
            TwoSupplies f(true, currents ? std::function([](const std::string &text) { return with_currents(text, {.curved = true, .receivers = true}); }) : nullptr);
            f.option("crosstalk", crosstalk);
            const auto plain = f.see();
            // The load's voltage, from unknown.
            f.volts("VDD_B", 1.2);
            const auto crossed = f.see();
            EXPECT_NE(crossed, plain);
            f.undo();
            EXPECT_EQ(f.see(), plain);
            f.volts("VDD_B", 1.2);
            EXPECT_EQ(f.see(), crossed);
            // Which supply the driver has: one whose voltage isn't known.
            upf_lines(f, {"create_supply_net VDD_C", "connect_supply_net VDD_C -pins {u1/VDD}"});
            EXPECT_EQ(f.see(), plain);
            f.undo();
            EXPECT_EQ(f.see(), crossed);
            // Another cell there, and another driver.
            f.swap("u1", "INV_X2");
            EXPECT_NE(f.see(), crossed);
            f.undo();
            EXPECT_EQ(f.see(), crossed);
            // The net's own RC.
            f.wire("v", "u1/Z", "u2/A", f.neighbour, 6, 900);
            EXPECT_NE(f.see(), crossed);
            f.undo();
            EXPECT_EQ(f.see(), crossed);
        }
}

// What a neighbour adds is measured at the load's threshold too, wherever that is in the driver's swing.
TEST(NetCrossings, CrosstalkAtTheLoadsThreshold)
{
    TwoSupplies f;
    f.option("crosstalk", "1");
    const auto noise = [&](int rf)
    {
        const auto delays = f.delays();
        const CrosstalkDelta *found = delays->crosstalk(Rows::edge(*delays, "u2/A"));
        EXPECT_TRUE(found);
        return found ? found->delay[late][rf] : 0;
    };
    const double rises = noise(rise), falls = noise(fall);
    EXPECT_GT(rises, 0);
    EXPECT_GT(falls, 0);
    f.volts("VDD_B", 1.2);
    EXPECT_GT(std::abs(noise(rise) - rises), 0.01 * rises);
    EXPECT_GT(std::abs(noise(fall) - falls), 0.01 * falls);
}

// The load sees the driver's transition over its own swing, and so how it varies too.
TEST(NetCrossings, TransitionsVaryOverTheLoadsSwing)
{
    TwoSupplies f;
    f.option("statistical_timing", "on");
    {
        le::ext::WriteView view = f.session.write("vary");
        ASSERT_TRUE(view.create_sta_cell_variation({.corner = view.root().get_sta_scenario(f.scenario)->corner, .ratio = 0.1}));
    }
    const auto spread = [&]
    {
        const le::ext::ReadView view = f.session.read();
        Engine fresh(f.ctx.other("liberty").value());
        std::array<double, 2> out{};
        const auto kept = f.engine->delay_calc(view, f.scenario), anew = fresh.delay_calc(view, f.scenario);
        EXPECT_TRUE(kept && anew);
        if (!kept || !anew)
            return out;
        const auto &graph = (*kept)->graph();
        const auto at = [&](const DelayCalc &d, const char *pin, bool drives) { return std::sqrt(d.slew_variation(graph.vertex(graph.netlist().find_pin(pin), drives), late, rise).variance); };
        out = {at(**kept, "u1/Z", true), at(**kept, "u2/A", false)};
        EXPECT_EQ(out[0], at(**anew, "u1/Z", true));
        EXPECT_EQ(out[1], at(**anew, "u2/A", false));
        return out;
    };
    const auto plain = spread();
    EXPECT_GT(plain[0], 0);
    EXPECT_GT(plain[1], 0);
    f.volts("VDD_B", 1.2);
    const auto crossed = spread();
    EXPECT_EQ(crossed[0], plain[0]);
    EXPECT_GT(crossed[1], 1.1 * plain[1]);
    f.undo();
    EXPECT_EQ(spread(), plain);
}

// A resize's estimate has the crossing too.
TEST(NetCrossings, InAnEstimate)
{
    TwoSupplies f;
    f.sdc({"set_output_delay 1 -clock c [get_ports ya]"});
    Timing timing = Timing::of(f.session.handle());
    const auto slack = [&](const char *resized) -> double
    {
        const auto results = timing.update();
        EXPECT_TRUE(results) << (results ? "" : results.error().text);
        const le::ext::ReadView view = f.session.read();
        const auto estimate = timing.estimate_resize(*results, view, *results->pin("u1/A"), resized, f.scenario);
        EXPECT_TRUE(estimate) << (estimate ? "" : estimate.error().text);
        return estimate ? estimate->setup.resized.value_or(0) : 0;
    };
    const double plain = slack("INV_X2");
    f.swap("u1", "INV_X2");
    EXPECT_NEAR(slack("INV_X2"), plain, 1e-15);
    f.undo();
    f.volts("VDD_B", 1.2);
    const double estimated = slack("INV_X2");
    EXPECT_GT(std::abs(estimated - plain), 5e-12);
    f.swap("u1", "INV_X2");
    // The net to ya is between two voltages too, and an estimate doesn't go that far.
    EXPECT_NEAR(slack("INV_X2"), estimated, 1e-12);
}

TEST(NetCrossings, NeverSwitches)
{
    // The same X5 at 2 V, more than twice the driver's 0.9 V.
    TwoSupplies f(true, [](const std::string &text)
                  {
                      std::string out = text;
                      const std::string supply = "voltage_map (VDD, 1.2)";
                      return out.replace(out.find(supply), supply.size(), "voltage_map (VDD, 2)"); });
    const auto plain = f.see();
    f.volts("VDD_B", 2);
    const auto refused = [&]
    {
        const le::ext::ReadView view = f.session.read();
        const auto delays = f.engine->delay_calc(view, f.scenario);
        return delays ? std::string() : delays.error().id + " " + delays.error().text;
    };
    EXPECT_TRUE(refused().starts_with("STA-UPF-025 u1/Z never switches u2/A")) << refused();
    // An ideal net has no wire to measure, and a delay that is given isn't worked out.
    f.sdc({"set_ideal_network -no_propagate [get_nets v]"});
    EXPECT_EQ(refused(), "");
    f.undo();
    f.undo();
    EXPECT_EQ(f.see(), plain);
    f.volts("VDD_B", 2);
    EXPECT_FALSE(refused().empty());
    {
        const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
        ASSERT_TRUE(f.session.write("given").create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::NET, .from = pin("u1/Z"), .to = pin("u2/A"), .value = 1e-10}));
    }
    EXPECT_EQ(refused(), "");
}

// At a cell that a voltage exception names, a driver that never takes its load past the threshold
// doesn't stop timing. Its other nets are measured as before.
TEST(NetCrossings, NeverSwitchesAtAnException)
{
    TwoSupplies f;
    const auto refused = [&]
    {
        const le::ext::ReadView view = f.session.read();
        const auto delays = f.engine->delay_calc(view, f.scenario);
        return delays ? std::string() : delays.error().id;
    };
    const auto except = [&](const std::string &cell)
    {
        le::ext::WriteView view = f.session.write("except");
        ASSERT_TRUE(view.create_sta_voltage_exception({.corner = view.root().get_sta_scenario(f.scenario)->corner, .cells = {cell}}));
    };
    f.volts("VDD_B", 1.2);
    const auto plain = f.see();
    except("INV_X5"); // which has a library for 1.2 V
    EXPECT_EQ(f.see(), plain);
    f.volts("VDD_B", 2);
    for (const double x : f.see())
        EXPECT_TRUE(std::isfinite(x));
    // The same voltages and libraries, and it is an error again.
    f.undo();
    f.undo();
    except("INV_X9");
    f.volts("VDD_B", 2);
    EXPECT_EQ(refused(), "STA-UPF-021");
    f.undo();
    EXPECT_EQ(f.see(), plain);
}

// The same where the library is for the cell's voltage, so that only the exception itself changes.
TEST(NetCrossings, AnExceptionThatOnlyAllowsTheNet)
{
    TwoSupplies f(true, [](const std::string &text)
                  {
                      std::string out = text;
                      const std::string supply = "voltage_map (VDD, 1.2)";
                      return out.replace(out.find(supply), supply.size(), "voltage_map (VDD, 2)"); });
    f.volts("VDD_B", 2);
    const auto refused = [&]
    {
        const le::ext::ReadView view = f.session.read();
        const auto delays = f.engine->delay_calc(view, f.scenario);
        return delays ? std::string() : delays.error().id;
    };
    ASSERT_EQ(refused(), "STA-UPF-025");
    {
        le::ext::WriteView view = f.session.write("except");
        ASSERT_TRUE(view.create_sta_voltage_exception({.corner = view.root().get_sta_scenario(f.scenario)->corner, .cells = {"INV_X5"}}));
    }
    EXPECT_EQ(refused(), "");
    f.see();
    f.undo();
    EXPECT_EQ(refused(), "STA-UPF-025");
}
