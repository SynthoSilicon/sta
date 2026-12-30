// The constraint audit and sta_audit (STA-068, plan §5.8.9): a design for each
// kind it finds, with one that has it and one that doesn't.

#include "current_library.hpp"
#include "path_listing.hpp"

#include "model/analysis.hpp"
#include "report/audit.hpp"
#include "search/audit.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;
    using Found = std::map<std::string, std::string>; // object: why

    struct Audited : Paths
    {
        using Paths::Paths;

        Found found(AuditKind kind)
        {
            const Slacks &s = slacks();
            const le::ext::ReadView view = session.read();
            Found out;
            for (const Finding &f : audit(kind, view.root(),
                                          {.network = s.arrivals().clocks().network(),
                                           .delays = s.arrivals().clocks().delays_ptr().get(),
                                           .slacks = &s,
                                           .binding = {s.inputs().binding[early], s.inputs().binding[late]},
                                           .setup = s.inputs().setup,
                                           .hold = s.inputs().hold,
                                           .edge_limit = s.inputs().edge_limit}))
            {
                const auto &n = s.arrivals().graph().netlist();
                EXPECT_EQ(f.kind, kind);
                const std::string name = f.object == Finding::Object::pin    ? n.pin_name(f.index)
                                         : f.object == Finding::Object::net  ? n.nets()[f.index].name
                                         : f.object == Finding::Object::cell ? n.instances()[f.index].name
                                                                             : f.clock;
                EXPECT_TRUE(out.emplace(name, f.why).second) << name << " twice";
            }
            return out;
        }

        sta::Result<std::string> run_report(const std::vector<std::string> &args)
        {
            const le::ext::ReadView view = session.read();
            return sta::report::audit(*engine, view, args, "2026-01-02 03:04:05");
        }
        std::string report(const std::vector<std::string> &args)
        {
            const auto text = run_report(args);
            EXPECT_TRUE(text) << (text ? "" : text.error().text);
            return text.value_or("");
        }
        std::string refused(const std::vector<std::string> &args)
        {
            const auto text = run_report(args);
            return text ? "" : text.error().id;
        }
    };
}

TEST(Audit, ClockMissing)
{
    Audited f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]"});
    EXPECT_EQ(f.found(AuditKind::clock_missing), (Found{{"rb/CK", ""}}));
    f.sdc({"create_clock -name clk_b -period 1 [get_ports clk_b]"});
    EXPECT_EQ(f.found(AuditKind::clock_missing), Found{});
    // A constant clock pin needs none.
    STA_DELETE(f, clock, clocks, named("clk_b"));
    f.sdc({"set_case_analysis 0 [get_ports clk_b]"});
    EXPECT_EQ(f.found(AuditKind::clock_missing), Found{});
}

// A latch's enable, and an integrated clock gate's clock.
TEST(Audit, ClockMissingAtLatchesAndGates)
{
    Audited latches("latchy");
    EXPECT_EQ(latches.found(AuditKind::clock_missing), (Found{{"r0/CK", ""}, {"la/G", ""}, {"lb/G", ""}, {"r3/CK", ""}}));
    Audited gated("gated");
    EXPECT_EQ(gated.found(AuditKind::clock_missing), (Found{{"icg/CK", ""}, {"r1/CK", ""}, {"r2/CK", ""}, {"r3/CK", ""}}));
}

TEST(Audit, SeveralClocks)
{
    Audited f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1 [get_ports clk_b]",
           "create_generated_clock -name div2 -source [get_ports clk_a] -master_clock clk_a -divide_by 2 [get_pins div/Q]"});
    EXPECT_EQ(f.found(AuditKind::several_clocks), (Found{{"rm/CK", "clk_a, div2"}}));
    f.sdc({"create_clock -name fast -period 0.5 -add [get_ports clk_a]"});
    const Found three = f.found(AuditKind::several_clocks);
    EXPECT_EQ(three.at("rm/CK"), "clk_a, div2, fast");
    EXPECT_EQ(three.at("ra/CK"), "clk_a, fast");
    f.sdc({"set_clock_groups -physically_exclusive -group clk_a -group div2 -group fast"});
    EXPECT_EQ(f.found(AuditKind::several_clocks), Found{});
}

TEST(Audit, ClockIdeal)
{
    Audited f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1 [get_ports clk_b]", "create_clock -name virt -period 1", "set_propagated_clock clk_b"});
    EXPECT_EQ(f.found(AuditKind::clock_ideal), (Found{{"clk_a", "at 3 of 3 clock pins"}}));
    // Computed from the mux on.
    f.sdc({"set_propagated_clock [get_pins ckmux/Z]"});
    EXPECT_EQ(f.found(AuditKind::clock_ideal), (Found{{"clk_a", "at 2 of 3 clock pins"}}));
    f.sdc({"set_propagated_clock clk_a"});
    EXPECT_EQ(f.found(AuditKind::clock_ideal), Found{});
}

TEST(Audit, ClocksUnexpanded)
{
    Audited f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.00001 [get_ports clk_b]"});
    EXPECT_EQ(f.found(AuditKind::clocks_unexpanded), (Found{{"clk_a, clk_b", "none within 1000 edges"}}));
    f.sdc({"set_clock_groups -asynchronous -group clk_a -group clk_b"});
    EXPECT_EQ(f.found(AuditKind::clocks_unexpanded), Found{});
    STA_DELETE(f, clock_groups, clock_groups, all_objects);
    // An output's clock too.
    f.sdc({"create_clock -name clk_b -period 2 [get_ports clk_b]", "create_clock -name virt -period 1.00001", "set_output_delay 0.1 -clock virt [get_ports out]"});
    EXPECT_EQ(f.found(AuditKind::clocks_unexpanded), (Found{{"clk_b, virt", "none within 1000 edges"}}));
}

TEST(Audit, GeneratedClockBroken)
{
    Audited f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1 [get_ports clk_b]",
           "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    EXPECT_EQ(f.found(AuditKind::generated_clock_broken), Found{});
    f.sdc({"create_generated_clock -name lost -source [get_ports clk_a] -master_clock clk_b -divide_by 2 [get_pins ra/Q]"});
    EXPECT_EQ(f.found(AuditKind::generated_clock_broken), (Found{{"lost", "its master clk_b doesn't get to its -source pin clk_a"}}));
    STA_DELETE(f, clock, clocks, named("lost"));
    f.sdc({"create_generated_clock -name next -source [get_pins div/Q] -divide_by 2 [get_pins ra/Q]"});
    EXPECT_EQ(f.found(AuditKind::generated_clock_broken), Found{});
    STA_DELETE(f, clock, clocks, named("clk_a"));
    const Found none = f.found(AuditKind::generated_clock_broken);
    EXPECT_TRUE(none.contains("div2") && none.contains("next")) << none.size();
    EXPECT_TRUE(none.at("div2").starts_with("no edges: ")) << none.at("div2");
    EXPECT_EQ(f.found(AuditKind::clock_missing).at("div/CK"), "");
}

TEST(Audit, PortsWithoutDelay)
{
    Audited f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_EQ(f.found(AuditKind::input_without_delay), (Found{{"a", ""}, {"b", ""}, {"rst_n", ""}}));
    EXPECT_EQ(f.found(AuditKind::output_without_delay), (Found{{"out", ""}}));
    f.sdc({"set_input_delay 0.1 -clock clk [get_ports a]", "set_output_delay 0.1 -clock clk [get_ports out]", "set_case_analysis 1 [get_ports rst_n]"});
    EXPECT_EQ(f.found(AuditKind::input_without_delay), (Found{{"b", ""}}));
    EXPECT_EQ(f.found(AuditKind::output_without_delay), Found{});
}

TEST(Audit, DelayIncomplete)
{
    Audited f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports a]", "set_input_delay 0.1 -clock clk -max [get_ports b]",
           "set_output_delay 0.1 -clock clk -clock_fall -max -rise [get_ports out]", "set_input_delay 0.1 [get_ports rst_n]"});
    EXPECT_EQ(f.found(AuditKind::delay_incomplete),
              (Found{{"b", "input delay from clk rise: no -min"}, {"out", "output delay from clk fall: no -max -fall, no -min"}, {"rst_n", "input delay without a clock"}}));
    f.sdc({"set_input_delay 0.1 -clock clk -min [get_ports b]"});
    EXPECT_FALSE(f.found(AuditKind::delay_incomplete).contains("b"));
    // Without hold analysis nothing needs -min.
    ASSERT_TRUE(f.session.write("setup only").update_sta_scenario(f.scenario, {.hold = false}));
    EXPECT_EQ(f.found(AuditKind::delay_incomplete).at("out"), "output delay from clk fall: no -max -fall");
}

TEST(Audit, EndpointUnchecked)
{
    Audited f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "set_case_analysis 0 [get_ports sel]"});
    EXPECT_EQ(f.found(AuditKind::endpoint_unchecked), (Found{{"rb/D", "no clock gets to rb/CK"}, {"ra/D", "no data that a clock launches gets there"}}));
    f.sdc({"create_clock -name clk_b -period 1 [get_ports clk_b]", "set_input_delay 0.1 -clock clk_a [get_ports d]"});
    EXPECT_EQ(f.found(AuditKind::endpoint_unchecked), Found{});
    f.sdc({"set_false_path -to [get_pins rb/D]", "set_output_delay 0.1 [get_ports out]"});
    EXPECT_EQ(f.found(AuditKind::endpoint_unchecked), (Found{{"rb/D", "only false paths, or between clocks kept apart"}, {"out", "its output delay has no clock"}}));
    STA_DELETE(f, exception, exceptions, all_objects);
    // A maximum delay needs no clock.
    f.sdc({"set_clock_groups -asynchronous -group clk_a -group clk_b", "set_max_delay 1 -to [get_ports out]"});
    EXPECT_EQ(f.found(AuditKind::endpoint_unchecked), (Found{{"rb/D", "only false paths, or between clocks kept apart"}}));
}

// Data that gates a clock in a plain cell is checked too.
TEST(Audit, ClockGateUnchecked)
{
    Audited f("gated");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_EQ(f.found(AuditKind::endpoint_unchecked).at("gate/B"), "no data that a clock launches gets there");
    f.sdc({"set_input_delay 0.1 -clock clk [get_ports en2]"});
    EXPECT_FALSE(f.found(AuditKind::endpoint_unchecked).contains("gate/B"));
    EXPECT_EQ(f.found(AuditKind::clocks_unexpanded), Found{});
    f.sdc({"create_clock -name virt -period 1.00001", "set_input_delay 0.1 -clock virt [get_ports en2]"});
    EXPECT_EQ(f.found(AuditKind::clocks_unexpanded), (Found{{"clk, virt", "none within 1000 edges"}}));
}

TEST(Audit, LatchesInSeries)
{
    // On alternating phases.
    Audited apart("latchy");
    apart.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_EQ(apart.found(AuditKind::latches_in_series), Found{});
    // l2 after l1 through logic, l3 after a register, l4 behind itself.
    Audited f("series", R"(
module series (clk, d, q);
  input clk, d;
  output q;
  wire n1, n2, n3, n4, n5, n6, n7;
  LATCH_X1 l1 (.D(d), .G(clk), .Q(n1));
  INV_X1 i1 (.A(n1), .Z(n2));
  LATCH_X1 l2 (.D(n2), .G(clk), .Q(n3));
  DFF_X1 r (.D(n3), .CK(clk), .Q(n4));
  LATCH_X1 l3 (.D(n4), .G(clk), .Q(n5));
  NAND2_X1 g (.A(n5), .B(n7), .Z(n6));
  LATCH_X1 l4 (.D(n6), .G(clk), .Q(n7));
  BUF_X1 b (.A(n7), .Z(q));
endmodule
)");
    EXPECT_EQ(f.found(AuditKind::latches_in_series), Found{});
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_EQ(f.found(AuditKind::latches_in_series), (Found{{"l2/D", "both open at clk rise"}, {"l4/D", "both open at clk rise"}}));
    f.sdc({"set_disable_timing [get_cells i1]"});
    EXPECT_EQ(f.found(AuditKind::latches_in_series), (Found{{"l4/D", "both open at clk rise"}}));
}

TEST(Audit, Loop)
{
    Audited f("loop");
    const Found one = f.found(AuditKind::loop);
    ASSERT_EQ(one.size(), 1u);
    EXPECT_TRUE(one.begin()->second.ends_with(", a loop of 4 pins")) << one.begin()->second;
    f.sdc({"set_disable_timing -from B -to Z [get_cells g1]"});
    EXPECT_EQ(f.found(AuditKind::loop), Found{});
}

TEST(Audit, BlackBox)
{
    Audited f("boxed", R"(
module macro (a, z);
  input a;
  output z;
endmodule
module boxed (a, z);
  input a;
  output z;
  wire n;
  INV_X1 u (.A(a), .Z(n));
  macro m (.a(n), .z(z));
endmodule
)");
    EXPECT_EQ(f.found(AuditKind::black_box), (Found{{"m", "no library has it"}}));
}

TEST(Audit, NetWithoutRc)
{
    Audited f("chain");
    const std::size_t all = f.found(AuditKind::net_without_rc).size();
    EXPECT_GT(all, 1u);
    const auto corner = f.session.write("corner").create_rc_corner({.name = "typ"});
    ASSERT_TRUE(corner);
    const std::string net = f.found(AuditKind::net_without_rc).begin()->first;
    {
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        const std::uint32_t node = rc.add_node();
        rc.add_capacitor(node, 1e-15);
        const Index flat = f.netlist->find_net(net);
        for (const Index pin : f.netlist->nets()[flat].pins)
            if (f.netlist->pins()[pin].is_port())
                rc.add_port(node, le::OccurrenceOf<le::PortId>{f.netlist->pins()[pin].port, {}});
            else
                rc.add_pin(node, f.netlist->pin_occurrence(pin));
        ASSERT_TRUE(rc.create(view, *corner, f.netlist->net_occurrence(flat), "mock"));
    }
    const Found rest = f.found(AuditKind::net_without_rc);
    EXPECT_EQ(rest.size(), all - 1);
    EXPECT_FALSE(rest.contains(net));
    f.sdc({"set_ideal_network [all_inputs]"});
    EXPECT_LT(f.found(AuditKind::net_without_rc).size(), rest.size());
}

TEST(Audit, CellWithoutCurrents)
{
    // INV_X2 has none, and NAND2_X1 only from A.
    const CurrentLibrary options{.given = [](const std::string &cell, const std::string &from) { return cell != "INV_X2" && from != "B"; }};
    Audited f("some", "module some (a, z);\n  input a;\n  output z;\n  wire n, m;\n  INV_X1 u1 (.A(a), .Z(n));\n  INV_X2 u2 (.A(n), .Z(m));\n  NAND2_X1 u3 (.A(m), .B(a), .Z(z));\nendmodule\n",
              {with_currents(standard_library(), options)});
    const Found without{{"u2", "its library has no output currents for u2/A to u2/Z"}, {"u3", "its library has no output currents for u3/B to u3/Z"}};
    const auto use = [&](const char *model)
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "delay_calc_model", model));
    };
    EXPECT_EQ(f.found(AuditKind::cell_without_currents), without);
    use("nldm");
    EXPECT_EQ(f.found(AuditKind::cell_without_currents), Found{});
    use("ccs");
    EXPECT_EQ(f.found(AuditKind::cell_without_currents), without);
}

TEST(Audit, CellWithoutVariation)
{
    Audited f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_EQ(f.found(AuditKind::cell_without_variation), Found{}); // timing isn't statistical
    f.vary(0.1, {"DFF_X1"});
    // Flops say nothing of their checks, and other cells nothing at all.
    const Found found = f.found(AuditKind::cell_without_variation);
    std::size_t flops = 0, others = 0;
    for (const auto &[object, text] : found)
        ++(text.starts_with("nothing says how the check from ") ? flops : others);
    EXPECT_GT(flops, 0u);
    EXPECT_GT(others, 0u);
    f.vary(0.1);
    const Found checks = f.found(AuditKind::cell_without_variation);
    EXPECT_EQ(checks.size(), 3u); // every flop, whichever its cell
    for (const auto &[object, text] : checks)
        EXPECT_TRUE(text.starts_with("nothing says how the check from ")) << text;
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "statistical_timing", "off"));
    }
    EXPECT_EQ(f.found(AuditKind::cell_without_variation), Found{});
}

TEST(ReportAudit, Report)
{
    Audited f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk -max [get_ports a]"});
    EXPECT_EQ(f.report({"-count", "2"}), R"(sta_audit -count 2
Design reg2reg, scenario default
sta 0.1.0, 2026-01-02 03:04:05

Summary
==================================
Found   What
==================================
 0      clock_missing             clock pins of registers and latches that no clock gets to
 0      several_clocks            such pins with clocks that set_clock_groups doesn't keep apart
 1      clock_ideal               clocks whose network has no computed delay
 0      clocks_unexpanded         clocks with paths between them and no common period
 0      generated_clock_broken    generated clocks without edges, or that their master doesn't get to
 2      input_without_delay       inputs without set_input_delay
 1      output_without_delay      outputs without set_output_delay
 1      delay_incomplete          input and output delays without a clock, or not set for every case
 3      endpoint_unchecked        data pins and outputs where no path is checked
 0      latches_in_series         latches that get data from another that is open at the same time
 0      loop                      combinational loops, which are cut at one place
 0      black_box                 cells without timing
11      net_without_rc            nets without parasitics
 0      cell_without_currents     cells timed by their delay tables where others have output currents
 0      cell_without_variation    cells whose delays or checks count as exact in statistical timing
 0      level_shifter_missing     pins at another voltage than their driver, without a level shifter
 0      level_shifter_wrong       level shifters for another direction or other voltages
 0      isolation_missing         pins that are on while their driver is off, without isolation
 0      always_on_switched        always-on cells whose supply comes from a power switch
 0      supply_mismatch           power pins on another supply in the netlist than in the power intent
 0      other_voltage             cells timed with a library for another voltage, by a voltage exception
==================================

clock_ideal: 1
===============================
Details                   Clock
===============================
at 3 of 3 clock pins      clk
===============================

input_without_delay: 2
===
Pin
===
rst_n
b
===

output_without_delay: 1
===
Pin
===
out
===

delay_incomplete: 1
=======================================
Details                             Pin
=======================================
input delay from clk rise: no -min  a
=======================================

endpoint_unchecked: 3
=============================================
Details                                   Pin
=============================================
no data that a clock launches gets there  r1/RN
no data that a clock launches gets there  r2/D
=============================================

1 more; -count shows more of them

net_without_rc: 11
===
Net
===
clk
rst_n
===

9 more; -count shows more of them

)");
    const std::string only = f.report({"-only", "clock_ideal loop", "-count", "0"});
    EXPECT_TRUE(only.contains("clock_ideal") && only.contains("loop") && !only.contains("black_box") && !only.contains("Details")) << only;
    const std::string skip = f.report({"-skip", "clock_ideal"});
    EXPECT_TRUE(!skip.contains("\nclock_ideal: ") && !skip.contains(" clock_ideal  ") && skip.contains("black_box")) << skip;
    EXPECT_EQ(f.refused({"-only", "loop", "-skip", "loop"}), "STA-SDC-007");
    EXPECT_EQ(f.refused({"-only", "loops"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-only", ""}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-count", "-2"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-scenarios", "nope"}), "STA-SCN-005");
}

// Where timing itself fails, the rest is still looked for.
TEST(ReportAudit, WithoutTiming)
{
    Audited f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "create_clock -name other -period 1", "set_input_delay 0.1 -clock other [get_ports a]"});
    STA_DELETE(f, clock, clocks, named("other"));
    const std::string text = f.report({});
    EXPECT_TRUE(text.contains("Scenario default can't be timed: [STA-SRC-014] ")) << text;
    EXPECT_TRUE(text.contains("\n -      endpoint_unchecked  ")) << text;
    EXPECT_TRUE(text.contains("endpoint_unchecked wasn't looked for without timing.\n")) << text;
    EXPECT_TRUE(text.contains("input_without_delay: 2\n")) << text;
    EXPECT_FALSE(text.contains("net_without_rc wasn't")) << text;
}

// What several scenarios have is there once, with their names where not all do.
TEST(ReportAudit, Scenarios)
{
    Audited f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    {
        le::ext::WriteView view = f.session.write("second");
        f.mode = *sta::model::ensure_mode(view, "bare");
        ASSERT_TRUE(view.create_sta_scenario(sta::model::default_scenario("bare", f.mode, view.root().get_sta_scenario(f.scenario)->corner)));
    }
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports a]"});
    EXPECT_EQ(f.report({"-only", "input_without_delay output_without_delay"}), R"(sta_audit -only {input_without_delay output_without_delay}
Design reg2reg, scenarios default, bare
sta 0.1.0, 2026-01-02 03:04:05

Summary
==================================
Found   What
==================================
3       input_without_delay       inputs without set_input_delay
1       output_without_delay      outputs without set_output_delay
==================================

input_without_delay: 3
==============
Scenarios  Pin
==============
all        rst_n
default    a
all        b
==============

output_without_delay: 1
===
Pin
===
out
===

)");
}
