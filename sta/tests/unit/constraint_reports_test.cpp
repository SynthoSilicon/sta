// sta_exceptions, sta_constants, sta_cut_arcs, sta_units and sta_net, and
// unconstrained paths in sta_paths (STA-071, plan §5.13.3).

#include "report_fixture.hpp"

#include "report/constraints.hpp"
#include "report/net.hpp"
#include "report/paths.hpp"
#include "search/constants.hpp"

#include <gtest/gtest.h>
#include <le/parasitics.hpp>

#include <format>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    using namespace sta::test;
    using sta::report::cut_arcs;
    using sta::report::exceptions;
    using sta::report::net;
    using sta::report::report_paths;
    using sta::report::units;

    constexpr auto constant_pins = &sta::report::constants;
    const char *const clock2 = "create_clock -name clk -period 2 [get_ports clk]";

    void constrain(TextReports &f)
    {
        f.sdc({clock2, "set_input_delay 0.1 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]", "set_output_delay 0.1 -clock clk [get_ports out]"});
    }

    // s inverts into a NAND, a mux and an XOR, then a flop.
    const char *const gates = R"(
module gates (s, a, b, clk, o1, o2, o3, q);
  input s, a, b, clk;
  output o1, o2, o3, q;
  wire sn, t, o4;
  TIEHI_X1 h (.Z(t));
  INV_X1 i (.A(s), .Z(sn));
  NAND2_X1 g (.A(sn), .B(a), .Z(o1));
  MUX2_X1 m (.I0(a), .I1(b), .S(s), .Z(o2));
  XOR2_X1 x (.A(a), .B(s), .Z(o3));
  NAND2_X1 y (.A(t), .B(o1), .Z(o4));
  DFFR_X1 r (.D(o1), .CK(clk), .RN(o4), .Q(q));
endmodule
)";
}

TEST(ReportExceptions, Report)
{
    TextReports f("reg2reg");
    constrain(f);
    EXPECT_EQ(f.body(exceptions), "There are no exceptions.\n\n");
    f.sdc({"set_false_path -from [get_ports a]", "set_multicycle_path 2 -setup -from [get_pins r1/CK] -to [get_pins r3/D]", "set_multicycle_path 3 -setup -to [get_pins r3/D]",
           "set_max_delay 1.5 -through [get_pins g1/Z]", "set_min_delay 0.1 -to [get_ports out]", "group_path -name ins -from [get_ports b]"});
    EXPECT_EQ(f.text(exceptions), R"(sta_exceptions
Design reg2reg, scenario default, times in ns
sta 0.1.0, 2026-01-02 03:04:05

Exceptions: 6
===========================================================
Ends  Decided  Kind            Value  For    Set at   Paths
===========================================================
1     1        false path             both   t.sdc:1  from a
1     1        multicycle          2  setup  t.sdc:1  from r1/CK to r3/D
1     1        multicycle          3  setup  t.sdc:1  to r3/D
1     1        maximum delay   1.500  setup  t.sdc:1  through g1/Z
1     1        minimum delay   0.100  hold   t.sdc:1  to out
1     1        path group ins         both   t.sdc:1  from b
===========================================================

)");
    EXPECT_EQ(f.body(exceptions, {"-unused"}), R"(Every one of the 6 exceptions decides the timing of some path.

)");
}

// What decides nothing, and why: overridden, or on no path at all.
TEST(ReportExceptions, Unused)
{
    TextReports f("reg2reg");
    constrain(f);
    const auto counts = [&](const std::string &last)
    {
        const auto row = f.row(f.body(exceptions), last);
        return row.size() < 2 ? std::string("none") : row[0] + " " + row[1];
    };
    f.sdc({"set_multicycle_path 2 -setup -to [get_pins r3/D]"});
    EXPECT_EQ(counts("to r3/D"), "1 1");
    // A false path wins over it.
    f.sdc({"set_false_path -to [get_pins r3/D]"});
    const std::string both = f.body(exceptions, {"-unused"});
    EXPECT_TRUE(both.contains("Exceptions that decide nothing: 1\n") && both.contains("multicycle")) << both;
    EXPECT_EQ(f.row(both, "to r3/D")[0], "1");
    f.undo();
    // So does one that says more about the paths.
    f.sdc({"set_multicycle_path 3 -setup -from [get_clocks clk] -to [get_pins r3/D]"});
    EXPECT_TRUE(f.body(exceptions, {"-unused"}).contains("decide nothing: 1\n"));
    f.undo();
    // No path goes from the output's register through the first gate.
    f.sdc({"set_false_path -from [get_pins r3/CK] -through [get_pins g1/Z]"});
    EXPECT_EQ(counts("from r3/CK through g1/Z"), "0 0");
    f.undo();
    EXPECT_EQ(f.body(exceptions, {"-unused"}), "Every one of the 1 exceptions decides the timing of some path.\n\n");
    // Its endpoint's own check is off in the scenario: that isn't the exception's doing.
    ASSERT_TRUE(f.session.write("off").update_sta_scenario(f.scenario, {.setup = false}));
    EXPECT_EQ(counts("to r3/D"), "1 1");
}

// False paths themselves are followed to what they reach, each on its own.
TEST(ReportExceptions, FalsePaths)
{
    TextReports f("reg2reg");
    constrain(f);
    f.sdc({"set_false_path -from [get_pins r1/CK]", "set_false_path -through [get_pins g2/Z]", "set_false_path -from [get_clocks clk] -to [get_ports out]"});
    const std::string text = f.body(exceptions);
    // r1 starts paths to r3 only.
    EXPECT_EQ(f.row(text, "r1/CK")[0], "1") << text;
    EXPECT_EQ(f.row(text, "g2/Z")[0], "1") << text;
    EXPECT_EQ(f.row(text, "out")[0], "1") << text;
    // Reading the report leaves the timing as it was.
    for (const EndpointSlack &e : f.slacks().endpoints())
        EXPECT_NE(f.netlist->pin_name(f.slacks().arrivals().graph().vertices()[e.endpoint].pin), "r3/D");
}

// Random sets: without an exception that decides nothing, every slack is the same.
TEST(ReportExceptions, UnusedOnesChangeNothing)
{
    const std::vector<std::string> kinds{"set_false_path", "set_false_path -hold", "set_multicycle_path 2 -setup", "set_multicycle_path 1 -hold", "set_multicycle_path 3", "set_max_delay 1.2",
                                         "set_min_delay 0.05", "group_path -name one", "group_path -name two"};
    struct Design
    {
        const char *name;
        std::vector<const char *> commands;
        std::vector<std::string> from, through, to;
    };
    const std::vector<Design> designs{
        {"reg2reg", {clock2, "set_input_delay 0.1 -clock clk [concat [get_ports a] [get_ports rst_n]]", "set_output_delay 0.1 -clock clk [get_ports out]"},
         {"[get_ports a]", "[get_ports b]", "[get_pins r1/CK]", "[get_pins r2/CK]", "[get_clocks clk]"}, {"[get_pins g1/Z]", "[get_pins g2/B]", "[get_pins g2/Z]"},
         {"[get_pins r3/D]", "[get_ports out]", "[get_pins r1/D]", "[get_clocks clk]"}},
        {"multiclock", {"create_clock -name a -period 2 [get_ports clk_a]", "create_clock -name b -period 3 [get_ports clk_b]", "create_generated_clock -name half -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]",
                        "set_input_delay 0.1 -clock a [get_ports d]"},
         {"[get_clocks a]", "[get_clocks b]", "[get_clocks half]", "[get_pins ra/CK]", "[get_ports d]"}, {"[get_pins x1/Z]", "[get_pins ra/Q]", "[get_pins divinv/Z]"},
         {"[get_pins rb/D]", "[get_pins rm/D]", "[get_clocks half]", "[get_clocks b]"}},
        {"latchy", {"create_clock -name clk -period 0.6 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]"},
         {"[get_pins r0/CK]", "[get_pins la/G]", "[get_clocks clk]"}, {"[get_pins i1/Z]", "[get_pins b0/Z]"}, {"[get_pins la/D]", "[get_pins lb/D]", "[get_pins r3/D]"}}};
    std::mt19937 random(44);
    const auto any = [&](const auto &of) -> const auto & { return of[random() % of.size()]; };
    std::size_t unused = 0, used = 0;
    for (const Design &d : designs)
        for (int round = 0; round < 40; ++round)
        {
            SCOPED_TRACE(std::format("{} {}", d.name, round));
            TextReports f(d.name);
            for (const char *command : d.commands)
                f.sdc({command});
            for (int i = 0; i < 5; ++i)
            {
                std::string command = any(kinds);
                const unsigned points = 1 + random() % 7;
                for (const auto &[bit, flag, of] : {std::tuple(1u, " -from ", &d.from), std::tuple(2u, " -through ", &d.through), std::tuple(4u, " -to ", &d.to)})
                    if (points & bit)
                        command += flag + any(*of);
                (void)f.run(command); // (a few can't be: STA-SRC-019 says so below)
            }
            const auto slacks = [&]
            {
                std::map<std::tuple<VertexId, int, std::string>, double> out;
                const Slacks &s = f.slacks();
                for (const EndpointSlack &e : s.endpoints())
                    out[{e.endpoint, e.mm, s.group_name(e.group)}] = e.slack;
                return out;
            };
            {
                const le::ext::ReadView view = f.session.read();
                if (!f.engine->slacks(view, f.scenario))
                    continue;
            }
            const auto before = slacks();
            std::vector<le::StaExceptionId> ids;
            for (const auto &e : f.slacks().arrivals().exceptions().all())
                ids.push_back(e.id);
            // The table's rows are in their order.
            const std::string text = f.body(exceptions, {"-count", "100"});
            std::size_t at = 0;
            for (int i = 0; i < 4; ++i)
                at = text.find('\n', at) + 1;
            for (const le::StaExceptionId id : ids)
            {
                std::istringstream line(text.substr(at, text.find('\n', at) - at));
                at = text.find('\n', at) + 1;
                std::size_t matched = 0, decided = 0;
                ASSERT_TRUE(line >> matched >> decided) << text;
                EXPECT_LE(decided, matched);
                ++(decided ? used : unused);
                if (decided)
                    continue;
                ASSERT_TRUE(f.session.write("without").delete_sta_exception(id));
                const auto after = slacks();
                EXPECT_EQ(after.size(), before.size()) << text;
                for (const auto &[key, slack] : before)
                    if (const auto same = after.find(key); same == after.end())
                        ADD_FAILURE() << f.name(std::get<0>(key)) << " is gone\n" << text;
                    else
                        EXPECT_NEAR(same->second, slack, 1e-19) << f.name(std::get<0>(key)) << "\n" << text;
                f.undo();
            }
        }
    // Enough of both.
    EXPECT_GT(unused, 100u);
    EXPECT_GT(used, 100u);
}

// A report after each thing it depends on has changed.
TEST(ReportExceptions, Follows)
{
    TextReports f("reg2reg");
    constrain(f);
    f.sdc({"set_multicycle_path 2 -setup -to [get_pins r3/D]"});
    const std::string before = f.body(exceptions);
    f.sdc({"set_disable_timing [get_pins g2/Z]"});
    EXPECT_EQ(f.row(f.body(exceptions), "to r3/D")[0], "0");
    f.undo();
    EXPECT_EQ(f.body(exceptions), before);
}

TEST(ReportExceptions, ModesAndOptions)
{
    TextReports f("reg2reg");
    constrain(f);
    f.sdc({"set_false_path -from [get_ports a]", "set_false_path -from [get_ports b]"});
    f.second("test");
    constrain(f);
    const std::string all = f.body(exceptions, {"-count", "1"});
    EXPECT_TRUE(all.contains("Exceptions of mode default: 2\n") && all.contains("1 more; -count shows more of them") && all.contains("There are no exceptions of mode test.")) << all;
    const std::string none = f.body(exceptions, {"-count", "0", "-scenarios", "default"});
    EXPECT_EQ(none, "Exceptions: 2\n\n");
    EXPECT_EQ(f.refused(exceptions, {"-count", "-1"}), "STA-RPT-001");
}

TEST(ReportConstants, Report)
{
    TextReports f("gates", gates);
    f.sdc({clock2, "set_case_analysis 1 [get_ports s]"});
    EXPECT_EQ(f.text(constant_pins), R"(sta_constants
Design gates, scenario default
sta 0.1.0, 2026-01-02 03:04:05

Constant pins
===================
Pins    Constant by
===================
 1      set_case_analysis or set_logic
 1      tie cell
12      logic and nets from those
===================

set_case_analysis or set_logic
========================================
Value  By                            Pin
========================================
1      set_case_analysis at t.sdc:1  s
========================================

tie cell
====================
Value  By        Pin
====================
1      TIEHI_X1  h/Z
====================

logic and nets from those
======================
Value  Comes from  Pin
======================
1      s           o1
1      s           i/A
0      s           i/Z
0      s           g/A
1      s           g/Z
1      s           m/S
1      s           x/B
1      h/Z         y/A
1      s           y/B
0      s, h/Z      y/Z
======================

2 more; -count shows more of them

)");
    f.undo();
    f.sdc({"set_case_analysis rising [get_ports s]"});
    EXPECT_TRUE(f.body(constant_pins).contains("rise only")) << f.body(constant_pins);
    f.undo();
    // Only the tie.
    const std::string tie = f.body(constant_pins);
    EXPECT_EQ(f.row(tie, "h/Z"), (std::vector<std::string>{"1", "TIEHI_X1", "h/Z"})) << tie;
    EXPECT_EQ(f.row(tie, "y/A"), (std::vector<std::string>{"1", "h/Z", "y/A"})) << tie;
    EXPECT_FALSE(f.body(constant_pins, {"-count", "0"}).contains("h/Z"));
    EXPECT_NE(f.refused(constant_pins, {"-digits", "2"}), "");
    EXPECT_EQ(f.refused(constant_pins, {"-count", "x"}), "STA-SDC-005");
    // Each constant pin is there once, with the value the graph has.
    f.sdc({"set_case_analysis 0 [get_ports s]"});
    const auto network = f.network();
    const auto all = sta::search::constants(f.session.read().root(), *network);
    const std::string text = f.body(constant_pins, {"-count", "100"});
    EXPECT_FALSE(all.empty());
    for (const sta::search::Constant &c : all)
    {
        const std::string pin = f.netlist->pin_name(network->graph().vertices()[c.vertex].pin);
        const auto row = f.row(text, pin);
        ASSERT_FALSE(row.empty()) << pin;
        EXPECT_EQ(row[0], *c.value ? "1" : "0") << pin;
    }
}

// One arc for each reason.
TEST(ReportCutArcs, Report)
{
    TextReports f("gates", gates);
    f.sdc({clock2, "set_case_analysis 1 [get_ports s]", "set_disable_timing -from A -to Z [get_cells y]"});
    EXPECT_EQ(f.text(cut_arcs), R"(sta_cut_arcs
Design gates, scenario default
sta 0.1.0, 2026-01-02 03:04:05

Arcs that aren't timed
=============================
Arcs    Reason        Meaning
=============================
 1      disabled      by set_disable_timing
19      constant      one of its pins is constant
 1      condition     constants at other pins, or a pin that makes one transition only, leave nothing to pass
 0      loop          a combinational loop is cut there
 1      preset_clear  preset and clear arcs, without timing_enable_preset_clear_arcs
=============================

disabled
============================================
Set on                    Type           Arc
============================================
y from A to Z at t.sdc:1  combinational  y/A -> Z
============================================

constant
============================
Constant  Type           Arc
============================
1 at g/Z  net            g/Z -> o1
1 at i/A  combinational  i/A -> Z
1 at s    net            s -> i/A
0 at g/A  combinational  g/A -> Z
1 at g/Z  combinational  g/B -> Z
0 at i/Z  net            i/Z -> g/A
1 at m/S  combinational  m/S -> Z
1 at s    net            s -> m/S
1 at x/B  combinational  x/B -> Z
1 at s    net            s -> x/B
============================

9 more; -count shows more of them

condition
==================
Type           Arc
==================
combinational  m/I0 -> Z
==================

preset_clear
==========
Type   Arc
==========
clear  r/RN -> Q
==========

)");
    EXPECT_EQ(f.body(cut_arcs, {"-reasons", "disabled"}), R"(Arcs that aren't timed
=========================
Arcs    Reason    Meaning
=========================
1       disabled  by set_disable_timing
=========================

disabled
============================================
Set on                    Type           Arc
============================================
y from A to Z at t.sdc:1  combinational  y/A -> Z
============================================

)");
    EXPECT_EQ(f.refused(cut_arcs, {"-reasons", "other"}), "STA-RPT-001");

    TextReports loop("loop");
    EXPECT_EQ(loop.body(cut_arcs, {"-reasons", "loop"}), R"(Arcs that aren't timed
=======================
Arcs    Reason  Meaning
=======================
1       loop    a combinational loop is cut there
=======================

loop
=========
Type  Arc
=========
net   g2/Z -> g1/B
=========

)");
    // Cut nowhere else once the mode opens it.
    loop.sdc({"set_disable_timing [get_cells g2]"});
    EXPECT_FALSE(loop.body(cut_arcs, {"-reasons", "loop"}).contains("->"));
}

// Every arc that passes nothing has a reason, and none that passes something.
TEST(ReportCutArcs, EveryArcHasOne)
{
    for (const char *commands : {"", "set_case_analysis 1 [get_ports s]", "set_case_analysis 0 [get_ports s]", "set_case_analysis rising [get_ports a]", "set_disable_timing [get_cells m]"})
    {
        SCOPED_TRACE(commands);
        TextReports f("gates", gates);
        f.sdc({clock2});
        if (*commands)
            f.sdc({commands});
        const auto network = f.network();
        const le::ext::ReadView view = f.session.read();
        const auto cells = f.engine->leaf_cells(view);
        ASSERT_TRUE(cells);
        const ArcCuts cuts = ModeArcs::cuts(view.root(), network->sdc_ptr().get(), network->graph(), **cells, false);
        const ModeArcs &arcs = *network->arcs_ptr();
        const auto &graph = network->graph();
        ASSERT_EQ(cuts.edges.size(), graph.edges().size());
        for (EdgeId e = 0; e < graph.edges().size(); ++e)
            if (!graph.edges()[e].removed)
                EXPECT_EQ(cuts.edges[e].why != ArcCut::Why::none, arcs.passes(e) == 0)
                    << f.netlist->pin_name(graph.vertices()[graph.edges()[e].from].pin) << " -> " << f.netlist->pin_name(graph.vertices()[graph.edges()[e].to].pin);
        for (std::uint32_t c = 0; c < graph.checks().size(); ++c)
            EXPECT_EQ(cuts.checks[c].why != ArcCut::Why::none, arcs.check_disabled(c)) << c;
    }
}

TEST(ReportUnits, Report)
{
    TextReports f("reg2reg");
    EXPECT_EQ(f.text(units), R"(sta_units
Design reg2reg, scenario default
sta 0.1.0, 2026-01-02 03:04:05

Units
=======================
Reports  SDC   Quantity
=======================
ns       ns    time
pF       pF    capacitance
kohm     kohm  resistance
V        V     voltage
-        mA    current
-        mW    power
=======================

)");
    f.second("other");
    EXPECT_TRUE(f.body(units).contains("Units of mode other"));
    EXPECT_FALSE(f.body(units, {"-scenarios", "other"}).contains("of mode"));
    EXPECT_NE(f.refused(units, {"-digits", "2"}), "");
}

TEST(ReportNet, Report)
{
    TextReports f("reg2reg");
    constrain(f);
    EXPECT_EQ(f.text(net, {"q1"}), R"(sta_net q1
Design reg2reg, scenario default, times in ns, loads in pF, resistances in kohm
sta 0.1.0, 2026-01-02 03:04:05

Net q1
==========================
Late    Early   Of the net
==========================
0.000   0.000   wire capacitance
0.004   0.004   capacitance with its pins and ports
0.000   0.000   resistance of all its segments
==========================
RC from: none
Drivers 1, loads 2, fanout 2

Late, drivers
================================================================
Rise    Fall    Slew rise  Slew fall  Capacitance  Cell      Pin
================================================================
                0.041      0.032      0.000        DFFR_X1   r1/Q
================================================================

Late, wire delay to the loads
================================================================
Rise    Fall    Slew rise  Slew fall  Capacitance  Cell      Pin
================================================================
0.000   0.000   0.041      0.032      0.002        NAND2_X1  g1/A
0.000   0.000   0.041      0.032      0.002        AOI21_X1  g2/B
================================================================

Early, drivers
================================================================
Rise    Fall    Slew rise  Slew fall  Capacitance  Cell      Pin
================================================================
                0.041      0.032      0.000        DFFR_X1   r1/Q
================================================================

Early, wire delay to the loads
================================================================
Rise    Fall    Slew rise  Slew fall  Capacitance  Cell      Pin
================================================================
0.000   0.000   0.041      0.032      0.002        NAND2_X1  g1/A
0.000   0.000   0.041      0.032      0.002        AOI21_X1  g2/B
================================================================

)");
    // By a pin on it, and more than one.
    EXPECT_EQ(f.body(net, {"r1/Q"}), f.body(net, {"q1"}));
    EXPECT_EQ(f.body(net, {"q1 n1"}), f.body(net, {"q1"}) + f.body(net, {"n1"}));
    EXPECT_EQ(f.refused(net, {"nope"}), "STA-RPT-003");
    EXPECT_EQ(f.refused(net, {"g1"}), "STA-RPT-003");
    EXPECT_EQ(f.refused(net, {}), "STA-SDC-006");
}

// Loads and RC that are set, and that aren't there.
TEST(ReportNet, WhereItsCapacitanceComesFrom)
{
    TextReports f("reg2reg");
    constrain(f);
    EXPECT_TRUE(f.body(net, {"n1"}).contains("\nRC from: none\n"));
    f.sdc({"set_load 0.02 [get_nets n1]"});
    const std::string given = f.body(net, {"n1"});
    EXPECT_TRUE(given.contains("\nA set_load on the net replaces it\n")) << given;
    EXPECT_EQ(f.row(given, "wire capacitance")[0], "0.020") << given;
    f.undo();

    le::RcCornerId typ;
    {
        le::ext::WriteView view = f.session.write("extract");
        typ = *view.create_rc_corner({.name = "typ"});
        const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
        ASSERT_TRUE(view.update_sta_corner(corner, {.rc_corner_early = std::string("typ"), .rc_corner_late = std::string("typ")}));
        le::ext::ParasiticsBuilder rc;
        const auto a = rc.add_node(), b = rc.add_node();
        rc.add_pin(a, f.netlist->pin_occurrence(f.netlist->find_pin("g1/Z")));
        rc.add_pin(b, f.netlist->pin_occurrence(f.netlist->find_pin("g2/A1")));
        rc.add_capacitor(a, 0.001 * pf);
        rc.add_capacitor(b, 0.002 * pf);
        rc.add_resistor(a, b, 500);
        rc.add_coupling(b, le::NetParasiticsId{}, 0, 0.004 * pf);
        ASSERT_TRUE(rc.create(view, typ, f.netlist->net_occurrence(f.netlist->find_net("n1")), "by hand"));
    }
    EXPECT_EQ(f.body(net, {"n1"}), R"(Net n1
==========================
Late    Early   Of the net
==========================
0.007   0.007   wire capacitance
0.004   0.004   of that to other nets, before the coupling factor
0.009   0.009   capacitance with its pins and ports
0.500   0.500   resistance of all its segments
==========================
RC from: by hand
Drivers 1, loads 1, fanout 1

Late, drivers
================================================================
Rise    Fall    Slew rise  Slew fall  Capacitance  Cell      Pin
================================================================
                0.093      0.078      0.000        NAND2_X1  g1/Z
================================================================

Late, wire delay to the loads
================================================================
Rise    Fall    Slew rise  Slew fall  Capacitance  Cell      Pin
================================================================
0.004   0.004   0.093      0.078      0.002        AOI21_X1  g2/A1
================================================================

Early, drivers
================================================================
Rise    Fall    Slew rise  Slew fall  Capacitance  Cell      Pin
================================================================
                0.089      0.074      0.000        NAND2_X1  g1/Z
================================================================

Early, wire delay to the loads
================================================================
Rise    Fall    Slew rise  Slew fall  Capacitance  Cell      Pin
================================================================
0.004   0.004   0.089      0.074      0.002        AOI21_X1  g2/A1
================================================================

)");
}

// A net that nothing drives, and one with several drivers: each has its own wire delays.
TEST(ReportNet, Drivers)
{
    TextReports none("floating", R"(
module floating (out);
  output out;
  wire n;
  INV_X1 u (.A(n), .Z(out));
endmodule
)");
    const std::string floating = none.body(net, {"n"});
    EXPECT_TRUE(floating.contains("\nDrivers 0, loads 1, fanout 1\n") && floating.contains("Late, loads\n") && !floating.contains("nan")) << floating;
    TextReports bus("tristate");
    const std::string several = bus.body(net, {"bus"});
    EXPECT_TRUE(several.contains("\nDrivers 2, ") && several.contains("Late, wire delay to the loads from ")) << several;
}

TEST(ReportNet, Scenarios)
{
    TextReports f("reg2reg");
    constrain(f);
    f.second("other");
    const std::string both = f.body(net, {"n1"});
    EXPECT_TRUE(both.contains("Net n1 in default") && both.contains("Net n1 in other")) << both;
}

// Paths nothing checks: from an input without a delay, and to an output without one.
TEST(ReportUnconstrained, Paths)
{
    TextReports f("reg2reg");
    f.sdc({clock2, "set_input_delay 0.1 -clock clk [get_ports a]"});
    const std::string before = f.body(report_paths, {"-count", "10", "-list"});
    EXPECT_EQ(f.refused(report_paths, {"-check", "unconstrained"}), "STA-RPT-001");
    f.option("timing_report_unconstrained", "true");
    EXPECT_EQ(f.body(report_paths, {"-check", "unconstrained", "-count", "10", "-list"}), R"(Unconstrained paths
====================================================
Path  Arrival  Check          Group  Start       End
====================================================
0     0.090    unconstrained  none   r3/CK rise  out rise
1     0.000    unconstrained  none   rst_n rise  r1/RN rise
2     0.000    unconstrained  none   b rise      r2/D rise
3     0.000    unconstrained  none   rst_n rise  r3/RN rise
====================================================

)");
    EXPECT_EQ(f.body(report_paths, {"-check", "unconstrained", "-to", "out"}), R"(Path 0
====================================================================
Start:    r3/CK
End:      out
Clocks:   clk rise to none
Check:    none
Arrival:  0.090 ns
Scenario: default
Status:   not checked
====================================================================

Data path
====================================================================
Cell    Wire    Fanout  Total   Properties            Reference  Pin
====================================================================
0.090   0.000   1       0.090   rise                  DFFR_X1    r3/CK -> Q
        0.000           0.090   rise                             out
====================================================================

Arrival
====================================================================
   0.000   clock latency at start
   0.090   data path
   0.090   arrival
====================================================================

)");
    EXPECT_EQ(f.body(report_paths, {"-check", "unconstrained", "-to", "r2/D"}), R"(Path 0
====================================================================
Start:    b
End:      r2/D
Clocks:   none to none
Check:    none
Arrival:  0.000 ns
Scenario: default
Status:   not checked
====================================================================

Data path
====================================================================
Cell    Wire    Fanout  Total   Properties            Reference  Pin
====================================================================
                1       0.000   rise                             b
        0.000           0.000   rise                  DFF_X1     r2/D
====================================================================

Arrival
====================================================================
   0.000   data path
   0.000   arrival
====================================================================

)");
    // With the others by default, after them; and not where a slack is asked for.
    const std::string all = f.body(report_paths, {"-count", "10", "-list"});
    EXPECT_TRUE(all.contains("unconstrained")) << all;
    EXPECT_EQ(f.body(report_paths, {"-count", "10", "-list", "-slack_below", "100"}).contains("unconstrained"), false);
    f.undo();
    EXPECT_EQ(f.body(report_paths, {"-count", "10", "-list"}), before);
}

// What a false path or a clock group leaves unchecked was meant to be: it isn't listed.
TEST(ReportUnconstrained, NotWhatIsMeant)
{
    TextReports f("multiclock");
    f.sdc({"create_clock -name a -period 2 [get_ports clk_a]", "create_clock -name b -period 2 [get_ports clk_b]"});
    f.option("timing_report_unconstrained", "true");
    const auto listed = [&](const std::string &pin)
    {
        const std::string all = f.body(report_paths, {"-check", "unconstrained", "-count", "100", "-list"});
        return all.contains("  " + pin + " rise\n") || all.contains("  " + pin + " fall\n");
    };
    EXPECT_FALSE(listed("rb/D"));
    EXPECT_TRUE(listed("out"));
    f.sdc({"set_false_path -to [get_pins rb/D]"});
    EXPECT_FALSE(listed("rb/D"));
    f.undo();
    f.sdc({"set_clock_groups -asynchronous -group a -group b"});
    EXPECT_FALSE(listed("rb/D"));
    f.undo();
    // Of the data at one pin, only what has no clock.
    EXPECT_TRUE(listed("ra/D")); // from d, without an input delay
    f.sdc({"set_input_delay 0.1 -clock a [get_ports d]"});
    EXPECT_FALSE(listed("ra/D"));
    // No clock at all at the register: nothing could be checked.
    TextReports g("multiclock");
    g.sdc({"create_clock -name a -period 2 [get_ports clk_a]"});
    g.option("timing_report_unconstrained", "true");
    EXPECT_TRUE(g.body(report_paths, {"-check", "unconstrained", "-to", "rb/D"}).contains("rb/D"));
}
