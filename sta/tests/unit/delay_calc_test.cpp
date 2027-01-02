// Delay calculation (STA-050, plan §5.7.1-5.7.2, §5.7.6-5.7.7, §5.6.4):
// NLDM lookups and thresholds, lumped loads, port drives, ideal nets, the
// no-RC fallback, and serial == parallel. Expected values come from the
// synthetic library's closed forms (a + b·slew + c·load, ns and pF): every
// table is linear, so lookups and extrapolations are exact.

#include "delaycalc/delay_calc.hpp"
#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/scenario.hpp"

#include "sdc_fixture.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <format>
#include <string>

namespace
{
    using namespace sta::delaycalc;
    using sta::netlist::Index;
    using sta::test::SdcFixture;

    constexpr double ns = 1e-9, pf = 1e-12, ff = 1e-15;

    // A closed-form table value: a + b·slew + c·load, slew in ns (the
    // library's own terms), load in pF; in seconds.
    struct Linear
    {
        double a, b, c;
        double operator()(double slew, double load) const { return (a + b * slew / ns + c * load / pf) * ns; }
    };
    // The synthetic library's coefficients (its .json), and its 20-80 slews
    // with derate 1: canonical = table / 0.6.
    const Linear inv1_rise{0.023, 0.21, 2.1}, inv1_fall{0.021, 0.16, 1.7}, inv1_rise_t{0.012, 0.105, 4.2}, inv1_fall_t{0.01, 0.085, 3.2};
    const Linear inv2_rise{0.035, 0.25, 2.5}, inv2_fall{0.033, 0.2, 2.1}, inv2_rise_t{0.02, 0.125, 5.0}, inv2_fall_t{0.018, 0.105, 4.0};
    const Linear buf1_rise{0.026, 0.22, 2.2}, buf1_rise_t{0.014, 0.11, 4.4}, buf1_fall{0.024, 0.17, 1.8}, buf1_fall_t{0.012, 0.09, 3.4};
    constexpr double span = 0.6;
    constexpr double inv1_a = 0.002 * pf, inv2_a = 0.004 * pf;

    void expect_near(double actual, double expected) { EXPECT_NEAR(actual, expected, std::abs(expected) * 1e-9 + 1e-21); }

    struct Timing : SdcFixture
    {
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);
        le::StaScenarioId scenario;

        explicit Timing(const std::string &design = "chain", const std::string &text = {}, const std::vector<std::string> &libs = {})
            : SdcFixture(design, text, libs)
        {
            le::ext::WriteView view = session.write("scenarios");
            scenario = (*sta::model::ensure_scenarios(view)).front();
        }

        std::shared_ptr<const DelayCalc> calc()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->delay_calc(view, scenario);
            EXPECT_TRUE(result) << result.error().text;
            return result ? *result : nullptr;
        }

        sta::graph::VertexId vertex(std::string_view pin, const DelayCalc &dc) const
        {
            const Index p = dc.graph().netlist().find_pin(pin);
            EXPECT_NE(p, sta::netlist::none) << pin;
            return dc.graph().vertex(p, dc.graph().netlist().pins()[p].drives() && dc.graph().netlist().pins()[p].direction ==
                                                                                       sta::netlist::PinDirection::inout);
        }

        // The edge from one pin to another.
        sta::graph::EdgeId edge(std::string_view from, std::string_view to, const DelayCalc &dc) const
        {
            const auto u = vertex(from, dc), v = vertex(to, dc);
            sta::graph::EdgeId found = sta::graph::none;
            dc.graph().for_each_out(u,
                                    [&](sta::graph::EdgeId e)
                                    {
                                        if (dc.graph().edges()[e].to == v)
                                            found = e;
                                    });
            EXPECT_NE(found, sta::graph::none) << from << " -> " << to;
            return found;
        }

        std::uint64_t engine_count(std::string_view id) const
        {
            auto c = engine->messages().count(id);
            return c ? c->count : 0;
        }
    };
}

TEST(DelayCalc, ThresholdsAndLookups)
{
    Thresholds t;
    t.lower[rise] = 0.3;
    t.upper[rise] = 0.7;
    t.derate = 0.5;
    t.derive();
    // 0.2 between 30% and 70%, derated by 0.5: a 0.25 full ramp.
    expect_near(t.to_canonical(0.2, rise), 0.25);
    expect_near(t.to_table(0.25, rise), 0.2);

    Timing f;
    const le::liberty::CompiledLibrary *lib = f.libraries->library("sta_tt_0p9v");
    ASSERT_TRUE(lib);
    const Thresholds lt = Thresholds::of(lib);
    EXPECT_DOUBLE_EQ(lt.lower[fall], 0.2);
    EXPECT_DOUBLE_EQ(lt.upper[rise], 0.8);
    EXPECT_DOUBLE_EQ(lt.input[rise], 0.5);
    const le::liberty::CompiledCell *inv = lib->cell("INV_X1");
    const le::liberty::CompiledArc &arc = inv->arcs.front();
    const Transitions tr = transitions(arc);
    EXPECT_TRUE(tr.has[rise][fall] && tr.has[fall][rise]);
    EXPECT_FALSE(tr.has[rise][rise] || tr.has[fall][fall]);
    // An edge-triggered arc: only the rising clock, both outputs.
    for (const le::liberty::CompiledArc &a : lib->cell("DFF_X1")->arcs)
        if (a.timing_type == le::LibertyTimingType::RISING_EDGE)
        {
            const Transitions d = transitions(a);
            EXPECT_TRUE(d.has[rise][rise] && d.has[rise][fall]);
            EXPECT_FALSE(d.has[fall][rise] || d.has[fall][fall]);
        }
    // A three-state enable: the edge its sense names, both outputs.
    std::size_t enables = 0;
    for (const le::liberty::CompiledArc &a : lib->cell("TBUF_X1")->arcs)
    {
        if (!is_three_state(a.timing_type))
            continue;
        ++enables;
        for (const auto &[sense, rises, falls] : {std::tuple(le::LibertyTimingSense::POSITIVE_UNATE, true, false), std::tuple(le::LibertyTimingSense::NEGATIVE_UNATE, false, true),
                                                  std::tuple(le::LibertyTimingSense::NON_UNATE, true, true)})
        {
            le::liberty::CompiledArc copy = a;
            copy.timing_sense = sense;
            const Transitions d = transitions(copy);
            for (const int out : {rise, fall})
            {
                EXPECT_EQ(d.has[rise][out], rises) << le::to_string(sense);
                EXPECT_EQ(d.has[fall][out], falls) << le::to_string(sense);
            }
            copy.timing_type = le::LibertyTimingType::THREE_STATE_ENABLE_RISE;
            EXPECT_EQ(transitions(copy).has[rise][rise], rises);
            EXPECT_FALSE(transitions(copy).has[rise][fall] || transitions(copy).has[fall][fall]);
        }
    }
    EXPECT_EQ(enables, 2u);
    // Inside the table, and linear extrapolation past its last load.
    auto in = arc_delay(arc, lt, fall, rise, 0.1 * ns, 0.01 * pf);
    ASSERT_TRUE(in);
    expect_near(in->delay, inv1_rise(0.06 * ns, 0.01 * pf));
    expect_near(in->slew, inv1_rise_t(0.06 * ns, 0.01 * pf) / span);
    EXPECT_EQ(in->beyond, 0.0);
    auto out = arc_delay(arc, lt, fall, rise, 0.1 * ns, 0.2 * pf);
    expect_near(out->delay, inv1_rise(0.06 * ns, 0.2 * pf));
    EXPECT_NEAR(out->beyond, (0.2 - 0.1) / (0.1 - 0.001), 1e-12);
}

// The chain, lumped: each edge's delay and slew from the previous slew
// and the next pin's capacitance; the port's set_load on `out`.
TEST(DelayCalc, LumpedChainMatchesClosedForms)
{
    Timing f;
    ASSERT_TRUE(f.run("set_input_transition 0.08 [get_ports in]"));
    ASSERT_TRUE(f.run("set_load 0.01 [get_ports out]"));
    auto dc = f.calc();
    ASSERT_TRUE(dc);
    // The port's slew: 0.08 measured 10-90 (the default) is a 0.1 ns ramp,
    // which INV_X1's 20-80 tables index as 0.06.
    expect_near(dc->slew(f.vertex("in", *dc), late, rise), 0.1 * ns);
    const auto *drive = dc->drive(dc->graph().netlist().find_port("in"));
    ASSERT_TRUE(drive);
    EXPECT_EQ(drive->kind[late][fall], DriveKind::input_transition);

    // u1 (INV_X1) into u2/A: the input falls, the output rises, and back.
    double s_rise = 0, s_fall = 0;
    {
        const auto e = f.edge("u1/A", "u1/Z", *dc);
        const EdgeTiming &t = dc->edge(e);
        expect_near(t.delay[late][fall][rise], inv1_rise(0.06 * ns, inv1_a));
        expect_near(t.delay[late][rise][fall], inv1_fall(0.06 * ns, inv1_a));
        EXPECT_FALSE(t.has(late, rise, rise));
        s_rise = inv1_rise_t(0.06 * ns, inv1_a) / span;
        s_fall = inv1_fall_t(0.06 * ns, inv1_a) / span;
        expect_near(t.slew[late][fall][rise], s_rise);
        expect_near(dc->slew(f.vertex("u1/Z", *dc), late, rise), s_rise);
        expect_near(dc->load(f.vertex("u1/Z", *dc), late, rise), inv1_a);
    }
    // The net edge: same thresholds, no wire: no delay, the slew passes.
    {
        const EdgeTiming &t = dc->edge(f.edge("u1/Z", "u2/A", *dc));
        EXPECT_EQ(t.delay[late][rise][rise], 0.0);
        expect_near(t.slew[late][rise][rise], s_rise);
        EXPECT_FALSE(t.has(late, rise, fall));
    }
    // u2 drives INV_X2's bigger input; its rising input is u1's rising output.
    {
        const EdgeTiming &t = dc->edge(f.edge("u2/A", "u2/Z", *dc));
        expect_near(t.delay[late][rise][fall], inv1_fall(s_rise * span, inv2_a));
        expect_near(t.delay[late][fall][rise], inv1_rise(s_fall * span, inv2_a));
        const double u2_fall = inv1_fall_t(s_rise * span, inv2_a) / span;
        const EdgeTiming &u3 = dc->edge(f.edge("u3/A", "u3/Z", *dc));
        expect_near(u3.delay[late][fall][rise], inv2_rise(u2_fall * span, inv1_a));
    }
    // u4 drives the port's 0.01 pF.
    expect_near(dc->load(f.vertex("u4/Z", *dc), late, fall), 0.01 * pf);
    expect_near(dc->net_capacitance(dc->graph().netlist().find_net("out"), early, rise), 0.01 * pf);
    // One corner: early equals late.
    const EdgeTiming &t = dc->edge(f.edge("u1/A", "u1/Z", *dc));
    EXPECT_EQ(t.delay[early][fall][rise], t.delay[late][fall][rise]);
    // No RC anywhere: every net is timed with its pins (one message).
    EXPECT_EQ(dc->stats().nets_without_rc, dc->stats().nets);
    EXPECT_EQ(f.engine_count("STA-DLY-002"), 1u);
    EXPECT_EQ(dc->fanout(dc->graph().netlist().find_net("n1")), 1u);
    // Nothing changed: the same result.
    EXPECT_EQ(f.calc(), dc);
}

// SDC transitions are measured between transition_lower_pct and
// transition_upper_pct (10-90 by default), whatever the libraries use.
TEST(DelayCalc, TransitionMeasureOption)
{
    Timing f;
    ASSERT_TRUE(f.run("set_input_transition 0.06 [get_ports in]"));
    auto first = f.calc();
    expect_near(first->slew(f.vertex("in", *first), late, rise), 0.06 / 0.8 * ns);
    {
        le::ext::WriteView view = f.session.write("options");
        ASSERT_TRUE(sta::model::set_option(view, "transition_lower_pct", "20"));
        ASSERT_TRUE(sta::model::set_option(view, "transition_upper_pct", "80"));
    }
    auto dc = f.calc();
    expect_near(dc->slew(f.vertex("in", *dc), late, rise), 0.1 * ns);
    expect_near(dc->edge(f.edge("u1/A", "u1/Z", *dc)).delay[late][fall][rise], inv1_rise(0.06 * ns, inv1_a));
    le::ext::WriteView view = f.session.write("bad");
    auto bad = sta::model::set_option(view, "transition_lower_pct", "85");
    ASSERT_FALSE(bad);
    EXPECT_NE(bad.error().text.find("must be below"), std::string::npos) << bad.error().text;
    // No transition reaches 100 %.
    bad = sta::model::set_option(view, "transition_upper_pct", "100");
    ASSERT_FALSE(bad);
    EXPECT_NE(bad.error().text.find("must be below 100"), std::string::npos) << bad.error().text;
    view.fail();
}

// A net between libraries with different thresholds: the driver's output
// crossing (50%) moves to the receiver's input threshold (40%), and the
// receiver reads the slew in its own 30-70 terms.
TEST(DelayCalc, ThresholdsDifferAcrossANet)
{
    const Linear y{0.03, 0.2, 2.0}, y_t{0.01, 0.1, 3.0};
    auto table = [](const Linear &l)
    {
        std::string rows;
        for (double s : {0.01, 0.5})
            rows += std::format("\"{}, {}\"{}", l.a + l.b * s + l.c * 0.001, l.a + l.b * s + l.c * 0.1, s == 0.5 ? "" : ", ");
        return std::format("index_1 (\"0.01, 0.5\"); index_2 (\"0.001, 0.1\"); values ({});", rows);
    };
    const std::string lib = std::format(R"(library (lib_3070) {{
  delay_model : table_lookup; time_unit : "1ns"; capacitive_load_unit (1, pf); pulling_resistance_unit : "1kohm";
  input_threshold_pct_rise : 40; input_threshold_pct_fall : 40; output_threshold_pct_rise : 40; output_threshold_pct_fall : 40;
  slew_lower_threshold_pct_rise : 30; slew_lower_threshold_pct_fall : 30; slew_upper_threshold_pct_rise : 70; slew_upper_threshold_pct_fall : 70;
  slew_derate_from_library : 1;
  lu_table_template (t2) {{ variable_1 : input_net_transition; variable_2 : total_output_net_capacitance; index_1 ("0.01, 0.5"); index_2 ("0.001, 0.1"); }}
  cell (BUF_Y) {{ area : 1;
    pin (A) {{ direction : input; capacitance : 0.003; }}
    pin (Z) {{ direction : output; function : "A";
      timing () {{ related_pin : "A"; timing_sense : positive_unate;
        cell_rise (t2) {{ {} }} cell_fall (t2) {{ {} }} rise_transition (t2) {{ {} }} fall_transition (t2) {{ {} }} }} }} }} }}
)",
                                        table(y), table(y), table(y_t), table(y_t));
    const std::string verilog = R"(module BUF_Y (A, Z); input A; output Z; endmodule
module thr (in, out); input in; output out; wire n1;
  BUF_X1 u1 (.A(in), .Z(n1));
  BUF_Y u2 (.A(n1), .Z(out));
endmodule
)";
    Timing f("thr", verilog, {lib});
    ASSERT_TRUE(f.run("set_input_transition 0.08 [get_ports in]"));
    auto dc = f.calc();
    ASSERT_TRUE(dc);
    const double load = 0.003 * pf;
    const double s = buf1_rise_t(0.06 * ns, load) / span;
    expect_near(dc->slew(f.vertex("u1/Z", *dc), late, rise), s);
    const EdgeTiming &net = dc->edge(f.edge("u1/Z", "u2/A", *dc));
    expect_near(net.delay[late][rise][rise], (0.4 - 0.5) * s);
    const double sf = buf1_fall_t(0.06 * ns, load) / span;
    expect_near(net.delay[late][fall][fall], (0.5 - 0.4) * sf);
    // BUF_Y looks the canonical slew up as 0.4·S (30-70).
    const EdgeTiming &u2 = dc->edge(f.edge("u2/A", "u2/Z", *dc));
    expect_near(u2.delay[late][rise][rise], y(0.4 * s, 0));
    expect_near(u2.slew[late][rise][rise], y_t(0.4 * s, 0) / 0.4);
}

// Input ports: a driving cell runs its arc at the port's load; set_drive
// is an RC charge; the latest of the three commands wins.
TEST(DelayCalc, PortDrives)
{
    Timing f;
    ASSERT_TRUE(f.run("set_driving_cell -lib_cell BUF_X1 -input_transition_rise 0.08 -input_transition_fall 0.04 [get_ports in]"));
    auto dc = f.calc();
    const Index in = dc->graph().netlist().find_port("in");
    const PortDrive *d = dc->drive(in);
    ASSERT_TRUE(d);
    EXPECT_EQ(d->kind[late][rise], DriveKind::driving_cell);
    expect_near(d->delay[late][rise], buf1_rise(0.06 * ns, inv1_a));
    expect_near(d->slew[late][rise], buf1_rise_t(0.06 * ns, inv1_a) / span);
    expect_near(d->delay[early][fall], buf1_fall(0.03 * ns, inv1_a));
    expect_near(dc->slew(f.vertex("in", *dc), late, fall), buf1_fall_t(0.03 * ns, inv1_a) / span);

    ASSERT_TRUE(f.run("set_drive 0.1 [get_ports in]"));  // 100 ohm
    dc = f.calc();
    d = dc->drive(in);
    EXPECT_EQ(d->kind[late][rise], DriveKind::resistance);
    const double rc = 100.0 * inv1_a;
    expect_near(d->delay[late][rise], rc);
    // An RC charge measured 10-90, as a full ramp.
    expect_near(d->slew[late][rise], rc * std::log(0.9 / 0.1) / 0.8);

    ASSERT_TRUE(f.run("set_input_transition -rise 0.03 [get_ports in]"));
    dc = f.calc();
    d = dc->drive(in);
    EXPECT_EQ(d->kind[late][rise], DriveKind::input_transition);
    EXPECT_EQ(d->kind[late][fall], DriveKind::resistance);  // only -rise replaced
    EXPECT_EQ(d->delay[late][rise], 0.0);
    expect_near(d->slew[late][rise], 0.03 / 0.8 * ns);

    // A clocked driving cell is kept for search, not applied here.
    ASSERT_TRUE(f.run("create_clock -name clk -period 10"));
    ASSERT_TRUE(f.run("set_driving_cell -lib_cell INV_X1 -clock clk [get_ports in]"));
    dc = f.calc();
    ASSERT_EQ(dc->clock_drives().size(), 1u);
    EXPECT_EQ(dc->clock_drives()[0].clock, "clk");
    EXPECT_EQ(dc->drive(in)->kind[late][rise], DriveKind::input_transition);
}

// A load beyond a table's last index extrapolates linearly and warns.
TEST(DelayCalc, ExtrapolationIsCountedAndWarned)
{
    Timing f;
    ASSERT_TRUE(f.run("set_input_transition 0.08 [get_ports in]"));
    ASSERT_TRUE(f.run("set_load 0.3 [get_ports out]"));
    auto dc = f.calc();
    EXPECT_EQ(dc->stats().extrapolated_edges, 1u);  // u4 only
    EXPECT_EQ(f.engine_count("STA-DLY-001"), 1u);
    const EdgeTiming &t = dc->edge(f.edge("u4/A", "u4/Z", *dc));
    EXPECT_GT(t.beyond, 2.0);
    const double s = dc->slew(f.vertex("u4/A", *dc), late, rise);
    expect_near(t.delay[late][rise][fall], inv1_fall(s * span, 0.3 * pf));
}

// set_ideal_network: no wire delay, the ideal transition as slew, through
// combinational cells unless -no_propagate.
TEST(DelayCalc, IdealNetworks)
{
    {
        Timing f;
        ASSERT_TRUE(f.run("set_input_transition 0.08 [get_ports in]"));
        ASSERT_TRUE(f.run("set_ideal_network [get_ports in]"));
        ASSERT_TRUE(f.run("set_ideal_transition 0.03 [get_ports in]"));
        auto dc = f.calc();
        const auto &n = dc->graph().netlist();
        for (std::string_view net : {"in", "n1", "n2", "n3", "out"})
            EXPECT_TRUE(dc->ideal(n.find_net(net))) << net;
        expect_near(dc->slew(f.vertex("u1/A", *dc), late, rise), 0.03 / 0.8 * ns);
        // Nets reached through cells have no ideal transition: slew 0.
        EXPECT_EQ(dc->slew(f.vertex("u2/A", *dc), late, rise), 0.0);
        EXPECT_EQ(dc->stats().nets_without_rc, 0u);
    }
    {
        Timing f;
        ASSERT_TRUE(f.run("set_input_transition 0.08 [get_ports in]"));
        ASSERT_TRUE(f.run("set_ideal_network -no_propagate [get_ports in]"));
        auto dc = f.calc();
        const auto &n = dc->graph().netlist();
        EXPECT_TRUE(dc->ideal(n.find_net("in")));
        EXPECT_FALSE(dc->ideal(n.find_net("n1")));
        EXPECT_EQ(dc->slew(f.vertex("u1/A", *dc), late, rise), 0.0);
        EXPECT_GT(dc->slew(f.vertex("u2/A", *dc), late, rise), 0.0);
    }
}

// A net with NetParasitics adds its wire capacitance; the others have none
// (.sta_rc_source says which). A set_load on a net is its wire instead.
TEST(DelayCalc, RcFallbackAndRcSource)
{
    Timing f;
    ASSERT_TRUE(f.run("set_input_transition 0.08 [get_ports in]"));
    std::shared_ptr<const sta::netlist::FlatNetlist> netlist;
    {
        le::ext::ReadView view = f.session.read();
        netlist = *f.engine->netlist(view);
    }
    {
        le::ext::WriteView view = f.session.write("extract");
        const le::RcCornerId corner = *view.create_rc_corner({.name = "typ"});
        const Index n1 = netlist->find_net("n1");
        le::ext::ParasiticsBuilder rc;
        const std::uint32_t a = rc.add_node(), b = rc.add_node();
        rc.add_pin(a, netlist->pin_occurrence(netlist->find_pin("u1/Z")));
        rc.add_pin(b, netlist->pin_occurrence(netlist->find_pin("u2/A")));
        rc.add_resistor(a, b, 10.0);
        rc.add_capacitor(a, 2 * ff);
        rc.add_capacitor(b, 3 * ff);
        ASSERT_TRUE(rc.create(view, corner, netlist->net_occurrence(n1), "mock"));
    }
    auto dc = f.calc();
    const Index n1 = netlist->find_net("n1");
    EXPECT_TRUE(dc->has_rc(n1, late));
    expect_near(dc->wire_capacitance(n1, late, rise), 5 * ff);
    expect_near(dc->load(f.vertex("u1/Z", *dc), late, rise), 5 * ff + inv1_a);
    // Its 10 ohms shield next to nothing of that (rc_delay_test.cpp).
    EXPECT_NEAR(dc->edge(f.edge("u1/A", "u1/Z", *dc)).delay[late][fall][rise], inv1_rise(0.06 * ns, 5 * ff + inv1_a), 1e-4 * ns);
    EXPECT_EQ(dc->stats().nets_without_rc, dc->stats().nets - 1);
    {
        le::ext::ReadView view = f.session.read();
        const le::Root &root = view.root();
        auto source = [&](std::string_view name)
        { return f.engine->rc_source(view, root.get_net_by_name(f.schematic, std::string(name))); };
        EXPECT_EQ(source("n1"), "parasitics:mock");
        EXPECT_EQ(source("n2"), "none");
    }
    ASSERT_TRUE(f.run("set_load -subtract_pin_load 0.01 [get_nets n2]"));
    dc = f.calc();
    const Index n2 = netlist->find_net("n2");
    EXPECT_TRUE(dc->has_rc(n2, late));
    expect_near(dc->wire_capacitance(n2, late, rise), 0.01 * pf - inv2_a);
    expect_near(dc->net_capacitance(n2, late, rise), 0.01 * pf);
}

// Wire-load settings are recorded but don't time: one info message per mode.
TEST(DelayCalc, WireLoadSettingsAreIgnored)
{
    Timing f;
    ASSERT_TRUE(f.run("set_wire_load_mode top"));
    f.calc();
    ASSERT_TRUE(f.run("set_input_transition 0.08 [get_ports in]"));
    f.calc();
    EXPECT_EQ(f.engine_count("STA-DLY-003"), 1u);
}

// Three-state arcs are timed unless ignore_tristate_enables.
TEST(DelayCalc, ThreeStateArcs)
{
    Timing f("tristate");
    // Both EN -> Z edges (enable and disable): how many transitions they time.
    auto timed = [&](const DelayCalc &dc)
    {
        int count = 0;
        const auto u = f.vertex("ta/EN", dc), v = f.vertex("ta/Z", dc);
        dc.graph().for_each_out(u,
                                [&](sta::graph::EdgeId e)
                                {
                                    if (dc.graph().edges()[e].to == v)
                                        for (int i : {rise, fall})
                                            for (int o : {rise, fall})
                                                count += dc.edge(e).has(late, i, o);
                                });
        return count;
    };
    auto dc = f.calc();
    EXPECT_EQ(timed(*dc), 4);  // enable: negative unate; disable: positive
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "ignore_tristate_enables", "1"));
    }
    dc = f.calc();
    EXPECT_EQ(timed(*dc), 0);
    EXPECT_TRUE(dc->edge(f.edge("ta/A", "ta/Z", *dc)).has(late, rise, rise));
}

// Each level runs in parallel; the result is the same for any thread count.
TEST(DelayCalc, ParallelEqualsSerial)
{
    std::string verilog = "module wide (in, ";
    std::string body;
    for (int i = 0; i < 300; ++i)
    {
        verilog += std::format("out{}{}", i, i + 1 < 300 ? ", " : ");\n");
        body += std::format("  wire w{0};\n  INV_X1 a{0} (.A(in), .Z(w{0}));\n  BUF_X1 b{0} (.A(w{0}), .Z(out{0}));\n", i);
    }
    verilog += "  input in;\n";
    for (int i = 0; i < 300; ++i)
        verilog += std::format("  output out{};\n", i);
    verilog += body + "endmodule\n";
    Timing f("wide", verilog);
    ASSERT_TRUE(f.run("set_input_transition 0.08 [get_ports in]"));
    for (int i = 0; i < 300; i += 7)
        ASSERT_TRUE(f.run(std::format("set_load {} [get_ports out{}]", 0.001 * (i % 13), i)));
    auto parallel = f.calc();
    ASSERT_TRUE(parallel);
    // The same inputs, serially.
    Inputs in;
    {
        le::ext::ReadView view = f.session.read();
        in.graph = *f.engine->graph(view);
        const le::StaScenarioData *s = view.root().get_sta_scenario(f.scenario);
        for (bool late : {false, true})
            in.binding[late] = *f.engine->corner_binding(view, s->corner, late);
        in.parasitics = *f.engine->parasitics(view);
        in.sdc = f.engine->compiled_sdc(view, s->mode);
        const auto libs = f.engine->libraries(view.root());
        in.libraries = {libs->libraries().front().get()};
        auto ran = DelayCalc::run(view.root(), in, nullptr, nullptr);
        ASSERT_TRUE(ran) << ran.error().text;
        const std::shared_ptr<const DelayCalc> serial = *ran;
        ASSERT_EQ(serial->graph().edges().size(), parallel->graph().edges().size());
        for (sta::graph::EdgeId e = 0; e < serial->graph().edges().size(); ++e)
            for (int mm : {early, late})
                for (int i : {rise, fall})
                    for (int o : {rise, fall})
                    {
                        const double a = serial->edge(e).delay[mm][i][o], b = parallel->edge(e).delay[mm][i][o];
                        EXPECT_TRUE((a != a && b != b) || a == b) << e;
                    }
        for (sta::graph::VertexId v = 0; v < serial->graph().vertices().size(); ++v)
            EXPECT_EQ(serial->slew(v, late, rise), parallel->slew(v, late, rise));
    }
}

// The later set_ideal_network says whether it goes on through cells, for
// each object of an earlier one.
TEST(DelayCalc, IdealNetworkOnPartOfAList)
{
    for (const bool stops : {false, true})
    {
        Timing f;
        ASSERT_TRUE(f.run(stops ? "set_ideal_network [concat [get_ports in] [get_nets n3]]" : "set_ideal_network -no_propagate [concat [get_ports in] [get_nets n3]]"));
        ASSERT_TRUE(f.run(stops ? "set_ideal_network -no_propagate [get_ports in]" : "set_ideal_network [get_ports in]"));
        auto dc = f.calc();
        const auto &n = dc->graph().netlist();
        EXPECT_TRUE(dc->ideal(n.find_net("in")));
        EXPECT_EQ(dc->ideal(n.find_net("n1")), !stops);
        EXPECT_TRUE(dc->ideal(n.find_net("n3")));
        EXPECT_EQ(dc->ideal(n.find_net("out")), stops);
    }
}
