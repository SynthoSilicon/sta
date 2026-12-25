// Plain cells that gate a clock (STA-065, plan §5.8.7): which level of the clock lets
// the enable through, set_clock_gating_check, and the checks by hand.

#include "check_fixture.hpp"

#include "report/paths.hpp"

#include <gtest/gtest.h>

#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    using namespace sta::test;
    using Active = ClockGate::Active;

    // An AND-type and an OR-type gate on the clock, after a buffer; en comes from a
    // register, en2 from one on the falling edge.
    const char *const design = R"(
module gates (clk, c2, d, s, y, z);
  input clk, c2, d, s;
  output y, z;
  wire k, nk, e1, e2, g1, g2, g3;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  INV_X1 ci (.A(k), .Z(nk));
  DFF_X1 r1 (.D(d), .CK(k), .Q(e1));
  DFF_X1 r2 (.D(d), .CK(nk), .Q(e2));
  NAND2_X1 a (.A(k), .B(e1), .Z(g1));
  NOR2_X1 o (.A(k), .B(e2), .Z(g2));
  MUX2_X1 m (.I0(k), .I1(e1), .S(s), .Z(g3));
  DFF_X1 r3 (.D(d), .CK(g1), .Q(y));
  DFF_X1 r4 (.D(d), .CK(g2), .Q(z));
  DFF_X1 r5 (.D(d), .CK(g3));
endmodule
)";
    const char *const clock = "create_clock -name clk -period 2 -waveform {0 0.8} [get_ports clk]";

    struct Gating : Checks
    {
        explicit Gating(const char *waves = clock) : Checks("gates", design)
        {
            sdc({waves, "set_propagated_clock [all_clocks]", "set_timing_derate -late 1.1", "set_timing_derate -early 0.9"});
            option("shared_clock_credit", "0");
        }
        // The clock's own `edge` at a pin, as its transition `rf`.
        double at_clock(const char *pin, int mm, int edge, int rf)
        {
            const auto a = arrivals();
            const auto &n = a->network();
            return a->arrival(0, n.point(0, n.graph().vertex(netlist->find_pin(pin), false)), mm, edge, rf);
        }
        double data(const char *pin, int mm)
        {
            const Arrivals &a = slacks().arrivals();
            double out = mm == late ? -1 : 1;
            for (const Arrival &x : a.at(a.graph().vertex(netlist->find_pin(pin), false)))
                for (int rf : {rise, fall})
                    if (is_set(x.v[mm][rf]))
                        out = mm == late ? std::max(out, x.v[mm][rf]) : std::min(out, x.v[mm][rf]);
            return out;
        }
    };
}

// An AND-type gate: the enable settles before the clock rises, and holds until it
// has fallen. An OR-type one: before it falls, and until it has risen.
TEST(Gating, SetupAndHold)
{
    Gating f;
    const Check and_setup = f.worst("a/B", CheckKind::setup), and_hold = f.worst("a/B", CheckKind::hold);
    expect_near(and_setup.relation, 2 * ns);
    expect_near(and_setup.slack(), 2 * ns + f.at_clock("a/A", early, rise, rise) - f.data("a/B", late));
    // What the edge at 0 launches must not come before the clock has fallen at 0.8.
    expect_near(and_hold.relation, 0.8 * ns);
    expect_near(and_hold.slack(), f.data("a/B", early) - 0.8 * ns - f.at_clock("a/A", late, fall, fall));
    EXPECT_LT(and_hold.slack(), 0);
    const Slacks &s = f.slacks();
    EXPECT_EQ(s.group_name(and_setup.group), "auto_clock_gating");
    // Launched as the clock falls at 0.8: before the fall at 2.8, after the rise at 2.
    const Check or_setup = f.worst("o/B", CheckKind::setup), or_hold = f.worst("o/B", CheckKind::hold);
    expect_near(or_setup.relation, 2 * ns);
    expect_near(or_setup.slack(), 2 * ns + f.at_clock("o/A", early, fall, fall) - f.data("o/B", late));
    expect_near(or_hold.relation, 1.2 * ns);
    expect_near(or_hold.slack(), f.data("o/B", early) - 1.2 * ns - f.at_clock("o/A", late, rise, rise));
    expect_near(s.summary(early).worst, std::min(and_hold.slack(), or_hold.slack()));
}

// From the other edge there is half a cycle for setup, and hold is at the launch.
TEST(Gating, FromTheOtherEdge)
{
    Gating f;
    f.sdc({"set_input_delay 0.1 -clock clk -clock_fall [get_ports s]", "set_clock_gating_check -high [get_cells m]"});
    const Check setup = f.worst("m/S", CheckKind::setup), hold = f.worst("m/S", CheckKind::hold);
    expect_near(setup.relation, 1.2 * ns);
    expect_near(hold.relation, 0);
    // The jitter between edges of different kinds, but none of an edge against itself.
    f.sdc({"set_clock_jitter -clock clk -duty_cycle 0.05 -cycle 0.03"});
    expect_near(f.slack("m/S", CheckKind::setup), setup.slack() - 0.05 * ns);
    expect_near(f.slack("m/S", CheckKind::hold), hold.slack());
}

// Of several pulses in a period the longest is the one held through.
TEST(Gating, SeveralPulses)
{
    Gating f("create_clock -name clk -period 5 -waveform {0 1 2 2.5} [get_ports clk]");
    expect_near(f.worst("a/B", CheckKind::setup).relation, 2 * ns);
    expect_near(f.worst("a/B", CheckKind::hold).relation, 1 * ns);
}

TEST(Gating, TwoClocks)
{
    Gating f;
    f.sdc({"create_clock -name other -period 4 -add [get_ports clk]"});
    // Both clocks at the gate, each with its own edges.
    std::set<int> clocks;
    for (const Check &c : f.at("a/B", CheckKind::setup))
        clocks.insert(c.clock);
    EXPECT_EQ(clocks.size(), 2u);
    f.sdc({"set_clock_groups -physically_exclusive -group clk -group other"});
    for (const Check &c : f.at("a/B", CheckKind::hold))
        EXPECT_EQ(Arrivals::tag(c.launch).clock, c.clock);
}

// The first that has a margin counts: the pin, the cell, the clock, the design.
TEST(Gating, Margins)
{
    Gating f;
    const double setup = f.slack("a/B", CheckKind::setup), hold = f.slack("a/B", CheckKind::hold), other = f.slack("o/B", CheckKind::setup);
    f.sdc({"set_clock_gating_check -setup 0.1 -hold 0.05"});
    expect_near(f.slack("a/B", CheckKind::setup), setup - 0.1 * ns);
    expect_near(f.slack("a/B", CheckKind::hold), hold - 0.05 * ns);
    f.sdc({"set_clock_gating_check -setup 0.2 [get_clocks clk]"});
    expect_near(f.slack("a/B", CheckKind::setup), setup - 0.2 * ns);
    expect_near(f.slack("a/B", CheckKind::hold), hold - 0.05 * ns);
    f.sdc({"set_clock_gating_check -setup 0.03 [get_cells a]"});
    expect_near(f.slack("a/B", CheckKind::setup), setup - 0.03 * ns);
    expect_near(f.slack("o/B", CheckKind::setup), other - 0.2 * ns);
    f.sdc({"set_clock_gating_check -setup 0.04 [get_pins a/A]"});
    expect_near(f.slack("a/B", CheckKind::setup), setup - 0.04 * ns);
    f.sdc({"set_clock_gating_check -setup 0 [get_pins a/B]"});
    expect_near(f.slack("a/B", CheckKind::setup), setup);
    // By the enable's transition.
    f.sdc({"set_clock_gating_check -rise -setup 0.5 [get_pins a/B]"});
    for (const Check &c : f.at("a/B", CheckKind::setup))
        expect_near(c.value, c.rf == rise ? 0.5 * ns : 0);
    EXPECT_EQ(f.reported("STA-SRC-030"), 0u);
    // An integrated cell or a register has its library's.
    f.sdc({"set_clock_gating_check -setup 0.5 [get_cells r1]"});
    f.slacks();
    EXPECT_EQ(f.reported("STA-SRC-030"), 1u);
}

// A gate whose function doesn't say needs -high or -low.
TEST(Gating, Level)
{
    Gating f;
    f.slacks();
    EXPECT_EQ(f.reported("STA-SRC-022"), 1u); // m/I1; no data gets to m/S yet
    f.sdc({"set_input_delay 0.1 -clock clk [get_ports s]"});
    EXPECT_TRUE(f.at("m/S", CheckKind::setup).empty());
    EXPECT_EQ(f.reported("STA-SRC-022"), 2u);
    // On the design it is for such gates only.
    f.sdc({"set_clock_gating_check -low"});
    EXPECT_EQ(f.worst("m/S", CheckKind::setup).clock_rf, fall);
    EXPECT_EQ(f.worst("a/B", CheckKind::setup).clock_rf, rise);
    EXPECT_EQ(f.reported("STA-SRC-022"), 2u);
    f.sdc({"set_clock_gating_check -high [get_cells m]"});
    EXPECT_EQ(f.worst("m/S", CheckKind::setup).clock_rf, rise);
    // On the gate it counts before the function.
    f.sdc({"set_clock_gating_check -low [get_cells a]"});
    EXPECT_EQ(f.worst("a/B", CheckKind::setup).clock_rf, fall);
    EXPECT_EQ(f.worst("a/B", CheckKind::hold).clock_rf, rise);
}

// Which level of the clock lets the enable through, by the function and what is
// constant.
TEST(Gating, LevelFromTheFunction)
{
    Clocks f("levels", R"(
module levels (clk, a, b, c);
  input clk, a, b, c;
  wire w1, w2, w3, w4, one, zero;
  TIEHI_X1 t1 (.Z(one));
  TIELO_X1 t0 (.Z(zero));
  ISO_X1 iso (.A(clk), .ISO(a), .Z(w1));
  AOI21_X1 aoi (.A1(clk), .A2(a), .B(b), .Z(w2));
  MUX2_X1 mux (.I0(clk), .I1(zero), .S(a), .Z(w3));
  XOR2_X1 x (.A(clk), .B(a), .Z(w4));
  DFF_X1 r1 (.D(c), .CK(w1));
  DFF_X1 r2 (.D(c), .CK(w2));
  DFF_X1 r3 (.D(c), .CK(w3));
  DFF_X1 r4 (.D(c), .CK(w4));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    const auto active = [&](const char *pin)
    {
        const auto n = f.network();
        const auto gates = n->gates_at(vertex(*n, pin));
        EXPECT_EQ(gates.size(), 1u) << pin;
        return gates.empty() ? Active::unknown : gates.front().active;
    };
    EXPECT_EQ(active("iso/ISO"), Active::high); // though 1 is what closes it
    EXPECT_EQ(active("aoi/A2"), Active::high);
    EXPECT_EQ(active("aoi/B"), Active::low);
    EXPECT_EQ(active("mux/S"), Active::high); // against a constant 0
    EXPECT_EQ(active("x/B"), Active::unknown);
    // A constant enable isn't one.
    f.sdc({"set_case_analysis 0 [get_ports b]"});
    const auto n = f.network();
    EXPECT_TRUE(n->gates_at(vertex(*n, "aoi/B")).empty());
    EXPECT_EQ(active("aoi/A2"), Active::high);
}

TEST(Gating, Exceptions)
{
    Gating f;
    const double setup = f.slack("a/B", CheckKind::setup), hold = f.slack("a/B", CheckKind::hold);
    f.sdc({"set_multicycle_path 2 -setup -to [get_pins a/B]"});
    expect_near(f.slack("a/B", CheckKind::setup), setup + 2 * ns);
    expect_near(f.slack("a/B", CheckKind::hold), hold - 2 * ns);
    f.sdc({"set_multicycle_path 1 -hold -to [get_pins a/B]"});
    expect_near(f.slack("a/B", CheckKind::hold), hold);
    f.undo();
    f.undo();
    // To the edge that opens the gate: hold, though against the other edge, goes with it.
    f.sdc({"set_multicycle_path 2 -setup -rise_to [get_clocks clk]"});
    expect_near(f.slack("a/B", CheckKind::setup), setup + 2 * ns);
    expect_near(f.slack("a/B", CheckKind::hold), hold - 2 * ns);
    f.undo();
    f.sdc({"set_multicycle_path 2 -setup -fall_to [get_clocks clk]"});
    expect_near(f.slack("a/B", CheckKind::setup), setup);
    expect_near(f.slack("a/B", CheckKind::hold), hold);
    f.undo();
    f.sdc({"set_max_delay 0.5 -to [get_pins a/B]"});
    expect_near(f.slack("a/B", CheckKind::setup), setup - 1.5 * ns);
    f.sdc({"set_false_path -to [get_pins a/B]"});
    EXPECT_TRUE(f.at("a/B", CheckKind::setup).empty());
    EXPECT_EQ(f.reported("STA-SRC-019"), 0u);
}

// The clock path both ways share is given back, as at a register.
TEST(Gating, Credit)
{
    Gating f;
    f.sdc({"set_clock_gating_check -setup 2.5 [get_cells a]"}); // a violation: those get the credit
    const auto endpoint = [&]
    {
        const Slacks &s = f.slacks();
        return s.summary(late, s.clock_gating_group()).worst;
    };
    const double before = endpoint();
    f.option("shared_clock_credit", "1");
    // The buffer's rise, early and late: both branch off after it.
    expect_near(endpoint(), before + f.at_clock("c0/Z", late, rise, rise) - f.at_clock("c0/Z", early, rise, rise));
}

// Each thing a check depends on, changed alone between two reads of kept results.
TEST(Gating, FollowsEachDependency)
{
    Gating f;
    const auto see = [&] { return std::tuple(f.slack("a/B", CheckKind::setup), f.slack("a/B", CheckKind::hold), f.slacks().summary(early).worst); };
    const auto base = see();
    const auto follows = [&](const char *what, auto change)
    {
        SCOPED_TRACE(what);
        change();
        const auto changed = see();
        EXPECT_NE(changed, base);
        f.undo();
        EXPECT_EQ(see(), base);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_EQ(see(), changed);
        f.undo();
        EXPECT_EQ(see(), base);
    };
    const auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    follows("a margin of the design", sdc("set_clock_gating_check -setup 0.1"));
    follows("a margin of the clock", sdc("set_clock_gating_check -hold 0.1 [get_clocks clk]"));
    follows("a margin of the cell", sdc("set_clock_gating_check -setup 0.1 [get_cells a]"));
    follows("a margin of the enable", sdc("set_clock_gating_check -setup 0.1 [get_pins a/B]"));
    follows("a margin of the clock pin", sdc("set_clock_gating_check -setup 0.1 [get_pins a/A]"));
    follows("the level", sdc("set_clock_gating_check -low [get_cells a]"));
    follows("the clock's delay to the gate", sdc("set_load 0.05 [get_nets k]"));
    follows("the enable's delay", sdc("set_load 0.05 [get_nets e1]"));
    follows("the clock's waveform", sdc("create_clock -name clk -period 2 -waveform {0 1.3} [get_ports clk]"));
    follows("an uncertainty", sdc("set_clock_uncertainty 0.1 clk"));
    follows("a multicycle", sdc("set_multicycle_path 2 -setup -to [get_pins a/B]"));
    follows("a derate", sdc("set_timing_derate -early 0.8"));
    // Another function of the same pins.
    f.swap("a", "NOR2_X1");
    EXPECT_EQ(f.worst("a/B", CheckKind::setup).clock_rf, fall);
    f.undo();
    EXPECT_EQ(see(), base);
}

TEST(Gating, Report)
{
    Gating f;
    const le::ext::ReadView view = f.session.read();
    const auto text = sta::report::report_paths(*f.engine, view, std::vector<std::string>{"-digits", "4", "-count", "1", "-check", "hold"}, "2026-01-02 03:04:05");
    ASSERT_TRUE(text) << text.error().text;
    for (const char *what : {"End:      o/B", "Check:    clock gating hold\n", "auto_clock_gating"})
        EXPECT_TRUE(text->contains(what)) << what << " in:\n" << *text;
}
