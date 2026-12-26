// sta_clocks, sta_clock_skew and sta_shared_clock (STA-071, plan §5.13.3).

#include "report_fixture.hpp"

#include "report/clocks.hpp"
#include "search/paths.hpp"

#include <gtest/gtest.h>

#include <format>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;
    using sta::report::clock_skew;
    using sta::report::clocks;
    using sta::report::shared_clock;

    // A clock buffer that r1 and r2 share, one each after it, and r3 on the falling edge.
    const char *const tree = R"(
module tree (clk, d, q, p);
  input clk, d;
  output q, p;
  wire k, k1, k2, k3, a, b;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(k1));
  CKBUF_X1 c2 (.A(k), .Z(k2));
  INV_X1 c3 (.A(k), .Z(k3));
  DFF_X1 r1 (.D(d), .CK(k1), .Q(a));
  INV_X1 u (.A(a), .Z(b));
  DFF_X1 r2 (.D(b), .CK(k2), .Q(q));
  DFF_X1 r3 (.D(b), .CK(k3), .Q(p));
endmodule
)";

    void constrain(TextReports &f)
    {
        f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_propagated_clock [all_clocks]", "set_timing_derate -late 1.2", "set_timing_derate -early 0.8"});
    }
}

TEST(ReportClocks, EachKind)
{
    TextReports f("multiclock");
    EXPECT_EQ(f.body(clocks), "There are no clocks.\n\n");
    f.sdc({"create_clock -name a -period 2 [get_ports clk_a]", "create_clock -name b -period 3 -waveform {0.5 1.5} [get_ports clk_b]", "create_clock -name outside -period 4",
           "create_generated_clock -name half -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]", "set_propagated_clock [get_clocks a]"});
    EXPECT_EQ(f.text(clocks), R"(sta_clocks
Design multiclock, scenario default, times in ns
sta 0.1.0, 2026-01-02 03:04:05

Clocks
==========================================================
Period  Edges        Delays    Pins  Sources         Clock
==========================================================
2.000   0.000 1.000  computed  3     clk_a           a
3.000   0.500 1.500  ideal     1     clk_b           b
4.000   0.000 2.000  -         0     none (virtual)  outside
4.000   0.000 2.000  ideal     1     div/Q           half
==========================================================

Generated clocks
============================================
Made from its master  Master  Through  Clock
============================================
divided by 2          a       clk_a    half
============================================

)");
    EXPECT_EQ(f.body(clocks, {"-clocks", "half", "-digits", "1"}), R"(Clocks
=============================================
Period  Edges    Delays  Pins  Sources  Clock
=============================================
4.0     0.0 2.0  ideal   1     div/Q    half
=============================================

Generated clocks
============================================
Made from its master  Master  Through  Clock
============================================
divided by 2          a       clk_a    half
============================================

)");
    EXPECT_EQ(f.refused(clocks, {"-clocks", "nope"}), "STA-RPT-003");
    EXPECT_EQ(f.refused(clocks, {"-scenarios", "nope"}), "STA-SCN-005");
    EXPECT_EQ(f.refused(clocks, {"-digits", "99"}), "STA-RPT-001");
}

// Each way a generated clock is made from its master.
TEST(ReportClocks, Generated)
{
    TextReports f("multiclock");
    f.sdc({"create_clock -name a -period 2 [get_ports clk_a]"});
    const auto made = [&](const std::string &how)
    {
        f.sdc({("create_generated_clock -name g -source [get_ports clk_a] " + how + " [get_pins div/Q]").c_str()});
        const std::string text = f.body(clocks, {"-clocks", "g"});
        // After the title, two rules and the header.
        std::size_t at = text.find("Generated clocks");
        for (int i = 0; i < 4; ++i)
            at = text.find('\n', at) + 1;
        f.undo();
        return text.substr(at, text.find("  ", at) - at);
    };
    EXPECT_EQ(made("-divide_by 2"), "divided by 2");
    EXPECT_EQ(made("-divide_by 1"), "the same edges");
    EXPECT_EQ(made("-divide_by 1 -combinational"), "the same edges");
    EXPECT_EQ(made("-divide_by 2 -invert"), "divided by 2, inverted");
    EXPECT_EQ(made("-multiply_by 3"), "multiplied by 3");
    EXPECT_EQ(made("-multiply_by 2 -duty_cycle 40"), "multiplied by 2, 40 % high");
    EXPECT_EQ(made("-edges {1 3 5}"), "edges 1 3 5");
    EXPECT_EQ(made("-edges {1 3 5} -edge_shift {0 0.1 0}"), "edges 1 3 5, moved by 0.000 0.100 0.000");
}

// Two modes: a section each, and only the clocks asked for.
TEST(ReportClocks, Modes)
{
    TextReports f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    f.second("slow");
    f.sdc({"create_clock -name clk -period 3 [get_ports clk]", "create_clock -name other -period 5"});
    EXPECT_EQ(f.body(clocks), R"(Clocks in mode default
========================================================
Period  Edges        Delays  Pins  Sources         Clock
========================================================
1.000   0.000 0.500  ideal   3     clk             clk
========================================================

Clocks in mode slow
========================================================
Period  Edges        Delays  Pins  Sources         Clock
========================================================
3.000   0.000 1.500  ideal   3     clk             clk
5.000   0.000 2.500  -       0     none (virtual)  other
========================================================

)");
    const std::string one = f.body(clocks, {"-scenarios", "slow"});
    EXPECT_TRUE(one.contains("3.000") && !one.contains("1.000") && !one.contains("in mode")) << one;
    const std::string other = f.body(clocks, {"-clocks", "other"});
    EXPECT_TRUE(other.contains("Clocks in mode slow") && !other.contains("3.000")) << other;
}

TEST(ReportClockSkew, Report)
{
    TextReports f("tree", tree);
    EXPECT_EQ(f.body(clock_skew), "No clock gets to a register.\n\n");
    constrain(f);
    EXPECT_EQ(f.text(clock_skew), R"(sta_clock_skew
Design tree, scenario default, times in ns
sta 0.1.0, 2026-01-02 03:04:05

Skew
==========================================
Earliest  Latest  Skew    Pins  Clock edge
==========================================
0.071     0.107   0.036   2     clk rise
0.060     0.090   0.030   1     clk fall
==========================================

clk rise, latest
================================
Early   Late    Cells  Edge  Pin
================================
0.071   0.107   2      rise  r1/CK
0.071   0.107   2      rise  r2/CK
================================

clk rise, earliest
================================
Early   Late    Cells  Edge  Pin
================================
0.071   0.107   2      rise  r1/CK
0.071   0.107   2      rise  r2/CK
================================

clk fall, latest
================================
Early   Late    Cells  Edge  Pin
================================
0.060   0.090   2      rise  r3/CK
================================

clk fall, earliest
================================
Early   Late    Cells  Edge  Pin
================================
0.060   0.090   2      rise  r3/CK
================================

)");
    // The numbers are the clock arrivals'.
    const auto at = f.arrivals();
    const ClockNetwork &n = at->network();
    const auto when = [&](const char *pin, int mm, int edge)
    { return std::format("{:.3f}", at->arrival(0, n.point(0, n.graph().vertex(f.netlist->find_pin(pin), false)), mm, edge, rise) / ns); };
    const std::string all = f.body(clock_skew);
    for (const auto &[pin, edge] : {std::pair("r1/CK", rise), std::pair("r2/CK", rise), std::pair("r3/CK", fall)})
    {
        const auto row = f.row(all, pin);
        ASSERT_GE(row.size(), 5u) << pin;
        EXPECT_EQ(row[0], when(pin, early, edge)) << pin;
        EXPECT_EQ(row[1], when(pin, late, edge)) << pin;
        EXPECT_EQ(row[2], "2") << pin;
    }
    // Counts and refusals.
    const std::string summary = f.body(clock_skew, {"-count", "0"});
    EXPECT_FALSE(summary.contains("r1/CK")) << summary;
    EXPECT_EQ(all.substr(0, summary.size()), summary);
    const std::string one = f.body(clock_skew, {"-count", "1"});
    EXPECT_NE(one.contains("r1/CK"), one.contains("r2/CK")) << one;
    EXPECT_EQ(f.refused(clock_skew, {"-count", "-1"}), "STA-RPT-001");
    EXPECT_EQ(f.refused(clock_skew, {"-clocks", "nope"}), "STA-RPT-003");
}

// An ideal clock has its latency everywhere; a clock no register is on has no skew.
TEST(ReportClockSkew, Ideal)
{
    TextReports f("tree", tree);
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_clock_latency 0.3 [get_clocks clk]", "create_clock -name outside -period 2"});
    const auto row = f.row(f.body(clock_skew), "clk rise");
    ASSERT_GE(row.size(), 4u);
    EXPECT_EQ(std::vector<std::string>(row.begin(), row.begin() + 4), (std::vector<std::string>{"0.300", "0.300", "0.000", "2"}));
    EXPECT_EQ(f.body(clock_skew, {"-clocks", "outside"}), "No clock gets to a register.\n\n");
}

TEST(ReportClockSkew, Scenarios)
{
    TextReports f("tree", tree);
    constrain(f);
    f.second("ideal");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]"});
    const std::string both = f.body(clock_skew, {"-count", "1"});
    EXPECT_TRUE(both.contains("Skew in default") && both.contains("Skew in ideal") && both.contains("clk rise in ideal, latest")) << both;
}

TEST(ReportSharedClock, Report)
{
    TextReports f("tree", tree);
    constrain(f);
    EXPECT_EQ(f.text(shared_clock, {"-from", "r1", "-to", "r2"}), R"(sta_shared_clock -from r1 -to r2
Design tree, scenario default, times in ns
sta 0.1.0, 2026-01-02 03:04:05

setup: clk rise at r1/CK to clk rise at r2/CK
=====================================
Late    Early   Difference  Edge  Pin
=====================================
0.000   0.000   0.000       rise  clk
0.000   0.000   0.000       rise  c0/A
0.054   0.036   0.018       rise  c0/Z
=====================================
Launch 0.107 at r1/CK, capture 0.071 at r2/CK
Credit 0.018

hold: clk rise at r1/CK to clk rise at r2/CK
=====================================
Late    Early   Difference  Edge  Pin
=====================================
0.000   0.000   0.000       rise  clk
0.000   0.000   0.000       rise  c0/A
0.054   0.036   0.018       rise  c0/Z
=====================================
Launch 0.071 at r1/CK, capture 0.107 at r2/CK
Credit 0.018

)");
    EXPECT_EQ(f.body(shared_clock, {"-from", "r1/CK", "-to", "r3/CK", "-check", "setup"}), R"(setup: clk rise at r1/CK to clk fall at r3/CK
=====================================
Late    Early   Difference  Edge  Pin
=====================================
                                  (both go through pins, but with opposite edges: only shared_clock_credit_edges either counts that)
=====================================
Launch 0.107 at r1/CK, capture 0.060 at r3/CK
Credit 0.000

)");
    // The credit is the one in the paths, for each check.
    for (const int mm : {early, late})
        for (const char *to : {"r2", "r3"})
        {
            const Slacks &s = f.slacks();
            const auto pin = f.netlist->find_pin(std::string(to) + "/D");
            double credit = -1;
            for (const TimingPath &p : find_paths(s, {.setup = mm == late, .hold = mm == early, .max_paths = 100}))
                if (s.arrivals().graph().vertices()[p.check.endpoint].pin == pin)
                    credit = p.check.credit;
            ASSERT_GE(credit, 0) << to;
            const std::string text = f.body(shared_clock, {"-from", "r1", "-to", to, "-check", mm == late ? "setup" : "hold"});
            EXPECT_TRUE(text.contains(std::format("\nCredit {:.3f}\n", credit / ns))) << text << credit;
        }
}

// Both ways go through the first buffer, with opposite edges.
TEST(ReportSharedClock, OppositeEdges)
{
    TextReports f("tree", tree);
    constrain(f);
    const std::vector<std::string> args{"-from", "r1", "-to", "r3", "-check", "setup"};
    const std::string same = f.body(shared_clock, args);
    EXPECT_TRUE(same.contains("only shared_clock_credit_edges either counts that") && same.contains("\nCredit 0.000\n")) << same;
    f.option("shared_clock_credit_edges", "either");
    const std::string any = f.body(shared_clock, args);
    EXPECT_EQ(f.row(any, "c0/Z")[3], "both") << any;
    EXPECT_FALSE(any.contains("Credit 0.000")) << any;
}

// Without derates nothing is given back; nor with the option off, which it says.
TEST(ReportSharedClock, NoCredit)
{
    TextReports f("tree", tree);
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_propagated_clock [all_clocks]"});
    const std::string none = f.body(shared_clock, {"-from", "r1", "-to", "r2", "-check", "setup"});
    EXPECT_TRUE(none.contains(" c0/Z\n") && none.contains("\nCredit 0.000\n")) << none;
    f.sdc({"set_timing_derate -late 1.2"});
    f.option("shared_clock_credit", "false");
    const std::string off = f.body(shared_clock, {"-from", "r1", "-to", "r2", "-check", "setup"});
    EXPECT_TRUE(off.contains("(not in slacks: shared_clock_credit is off)") && !off.contains("Credit 0.000")) << off;
}

// Two clocks without a common pin, and two that are kept apart.
TEST(ReportSharedClock, TwoClocks)
{
    TextReports f("multiclock");
    f.sdc({"create_clock -name a -period 2 [get_ports clk_a]", "create_clock -name b -period 2 [get_ports clk_b]", "set_propagated_clock [all_clocks]"});
    const std::string none = f.body(shared_clock, {"-from", "ra", "-to", "rb", "-check", "setup"});
    EXPECT_TRUE(none.contains("(no pin that both go through)") && none.contains("Credit 0.000")) << none;
    f.sdc({"set_clock_groups -asynchronous -group a -group b"});
    const std::string apart = f.body(shared_clock, {"-from", "ra", "-to", "rb", "-check", "setup"});
    EXPECT_TRUE(apart.contains("(clocks that set_clock_groups keeps apart)") && !apart.contains("Credit")) << apart;
}

// A mode without a clock at the registers doesn't keep the others from being reported.
TEST(ReportSharedClock, Modes)
{
    TextReports f("tree", tree);
    constrain(f);
    f.second("still");
    const std::string text = f.body(shared_clock, {"-from", "r1", "-to", "r2"});
    EXPECT_TRUE(text.contains("setup in default: clk rise at r1/CK") && text.contains("\nIn still, no clock starts data at r1.\n")) << text;
    EXPECT_EQ(f.refused(shared_clock, {"-from", "r1", "-to", "r2", "-scenarios", "still"}), "STA-RPT-003");
}

TEST(ReportSharedClock, Refused)
{
    TextReports f("tree", tree);
    constrain(f);
    EXPECT_EQ(f.refused(shared_clock, {"-from", "r1"}), "STA-SDC-006");
    EXPECT_EQ(f.refused(shared_clock, {"-from", "r1", "-to", "nope"}), "STA-RPT-003");
    EXPECT_EQ(f.refused(shared_clock, {"-from", "u", "-to", "r2"}), "STA-RPT-003");
    EXPECT_EQ(f.refused(shared_clock, {"-from", "r1", "-to", "u"}), "STA-RPT-003");
    EXPECT_EQ(f.refused(shared_clock, {"-from", "r1/D", "-to", "r2"}), "STA-RPT-003");
    EXPECT_EQ(f.refused(shared_clock, {"-from", "clk", "-to", "r2"}), "STA-RPT-003");
    EXPECT_EQ(f.refused(shared_clock, {"-from", "r1", "-to", "r2", "-check", "skew"}), "STA-RPT-001");
}
