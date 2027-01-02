// Electrical limits and sta_limits (STA-068, plan §5.8.9): which limit counts,
// what it is compared with, and the report.

#include "path_listing.hpp"

#include "model/analysis.hpp"
#include "report/limits.hpp"
#include "search/limits.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;

    std::string replaced(std::string text, const std::string &from, const std::string &to)
    {
        for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
            text.replace(at, from.size(), to);
        return text;
    }

    struct Limits : Paths
    {
        using Paths::Paths;

        LimitChecks checks(bool passing = true)
        {
            const Slacks &s = slacks();
            const le::ext::ReadView view = session.read();
            std::vector<const le::liberty::CompiledLibrary *> libraries;
            for (const auto &library : s.inputs().libraries->libraries())
                libraries.push_back(library.get());
            return check_limits(view.root(), {.arrivals = s.arrivals(), .binding = {s.inputs().binding[early], s.inputs().binding[late]}, .libraries = libraries, .passing = passing},
                                &engine->executor(), &engine->messages());
        }
        std::optional<LimitCheck> check(const std::string &pin, LimitKind kind)
        {
            const Index p = slacks().arrivals().graph().netlist().find_pin(pin); // edits make a new one
            EXPECT_NE(p, sta::netlist::none) << pin;
            for (const LimitCheck &c : checks().checks)
                if (c.pin == p && c.kind == kind)
                    return c;
            return std::nullopt;
        }
        double limit(const std::string &pin, LimitKind kind)
        {
            const auto c = check(pin, kind);
            return c ? c->limit : -1;
        }
        const DelayCalc &delays() { return *slacks().arrivals().clocks().delays_ptr(); }

        sta::Result<std::string> run_report(const std::vector<std::string> &args)
        {
            const le::ext::ReadView view = session.read();
            return sta::report::limits(*engine, view, args, "2026-01-02 03:04:05");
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

    const std::vector<const char *> clocked{"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.1 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]",
                                            "set_output_delay 0.1 -clock clk [get_ports out]"};
    void constrain(Limits &f)
    {
        for (const char *command : clocked)
            f.sdc({command});
    }
}

// The tightest of all that a pin has, whatever they are set on.
TEST(Limits, TheTightestCounts)
{
    Limits f("reg2reg");
    constrain(f);
    const auto expect = [&](double limit, LimitSource source)
    {
        const auto c = f.check("g1/Z", LimitKind::max_transition);
        ASSERT_TRUE(c);
        EXPECT_NEAR(c->limit, limit * ns, 1e-18);
        EXPECT_EQ(c->source, source);
    };
    // The library's is between 20 and 80 %, STA's transitions between 10 and 90 %.
    expect(0.5 * 0.8 / 0.6, LimitSource::library_default);
    f.sdc({"set_max_transition 0.9 [current_design]"});
    expect(0.5 * 0.8 / 0.6, LimitSource::library_default);
    f.sdc({"set_max_transition 0.5 [current_design]"});
    expect(0.5, LimitSource::design);
    f.sdc({"set_max_transition 0.6 [get_clocks clk]"});
    expect(0.5, LimitSource::design);
    f.sdc({"set_max_transition 0.4 [get_clocks clk]"});
    expect(0.4, LimitSource::clock);
    f.sdc({"set_max_transition 0.3 [get_cells g1]"});
    expect(0.3, LimitSource::cell);
    f.sdc({"set_max_transition 0.35 [get_pins g1/Z]"});
    expect(0.3, LimitSource::cell);
    f.sdc({"set_max_transition 0.2 [get_pins g1/Z]"});
    expect(0.2, LimitSource::pin);
    // Input pins too, but Liberty's default is for outputs.
    EXPECT_NEAR(f.limit("g1/A", LimitKind::max_transition), 0.3 * ns, 1e-18);
    STA_DELETE(f, drv_limit, drv_limits, all_objects);
    EXPECT_FALSE(f.check("g1/A", LimitKind::max_transition));
    expect(0.5 * 0.8 / 0.6, LimitSource::library_default);
}

// On one object the last command counts, for the cases it covers.
TEST(Limits, TheLastOnAnObjectCounts)
{
    Limits f("reg2reg");
    constrain(f);
    f.sdc({"set_max_transition 0.1 [get_pins g1/Z]", "set_max_transition 0.2 [concat [get_pins g1/Z] [get_pins g2/Z]]"});
    EXPECT_NEAR(f.limit("g1/Z", LimitKind::max_transition), 0.2 * ns, 1e-18);
    EXPECT_NEAR(f.limit("g2/Z", LimitKind::max_transition), 0.2 * ns, 1e-18);
    // Only falling: the rising one keeps its limit.
    f.sdc({"set_max_transition 0.001 -fall [concat [get_pins g1/Z] [get_pins g1/A]]"});
    const auto c = f.check("g1/Z", LimitKind::max_transition);
    ASSERT_TRUE(c);
    EXPECT_EQ(c->rf, fall);
    EXPECT_NEAR(c->limit, 0.001 * ns, 1e-18);
    f.sdc({"set_max_transition 0.3 -fall [concat [get_pins g1/Z] [get_pins g1/A]]"});
    EXPECT_NEAR(f.check("g1/Z", LimitKind::max_transition)->rf == fall ? 0.3 : 0.2, f.limit("g1/Z", LimitKind::max_transition) / ns, 1e-9);
}

// A clock's limit is for its network with -clock_path, for the data it launches
// with -data_path, and for both with neither.
TEST(Limits, ClockAndDataPaths)
{
    Limits f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.5 [get_ports clk_b]", "set_propagated_clock [all_clocks]",
           "set_case_analysis 0 [get_ports sel]", "set_max_transition 0.2 -clock_path [get_clocks clk_a]", "set_max_transition 0.1 -data_path [get_clocks clk_a]",
           "set_max_transition 0.05 [get_clocks clk_b]"});
    EXPECT_NEAR(f.limit("rm/CK", LimitKind::max_transition), 0.2 * ns, 1e-18);
    EXPECT_NEAR(f.limit("rb/D", LimitKind::max_transition), 0.1 * ns, 1e-18);
    EXPECT_NEAR(f.limit("rb/CK", LimitKind::max_transition), 0.05 * ns, 1e-18);
    EXPECT_NEAR(f.limit("rb/Q", LimitKind::max_transition), 0.05 * ns, 1e-18);
    // The same words on the design.
    f.sdc({"set_max_transition 0.01 -clock_path [current_design]"});
    EXPECT_NEAR(f.limit("rb/CK", LimitKind::max_transition), 0.01 * ns, 1e-18);
    EXPECT_NEAR(f.limit("rb/Q", LimitKind::max_transition), 0.05 * ns, 1e-18);
}

// What is compared with the limits is what delay calculation has.
TEST(Limits, ActualValues)
{
    Limits f("reg2reg");
    constrain(f);
    f.sdc({"set_max_capacitance 0.09 [current_design]", "set_min_capacitance 0.001 [current_design]", "set_load -min 0.02 [get_ports out]", "set_load -max 0.03 [get_ports out]"});
    const DelayCalc &d = f.delays();
    const auto v = vertex(*f.network(), "r3/Q");
    const auto most = f.check("r3/Q", LimitKind::max_capacitance), least = f.check("r3/Q", LimitKind::min_capacitance), slew = f.check("r3/Q", LimitKind::max_transition);
    ASSERT_TRUE(most && least && slew);
    EXPECT_NEAR(most->actual, 0.03 * pf, 1e-24);
    EXPECT_NEAR(most->slack(), 0.06 * pf, 1e-24);
    EXPECT_EQ(most->source, LimitSource::design);
    EXPECT_NEAR(least->actual, 0.02 * pf, 1e-24);
    EXPECT_NEAR(least->slack(), 0.019 * pf, 1e-24);
    EXPECT_NEAR(slew->actual, std::max(d.slew(v, late, rise), d.slew(v, late, fall)) * 0.8, 1e-18);
    EXPECT_EQ(slew->rf, d.slew(v, late, rise) >= d.slew(v, late, fall) ? rise : fall);
    // Only drivers have loads.
    EXPECT_FALSE(f.check("g1/A", LimitKind::max_capacitance));
}

// A limit on what a net goes to is the net's: its driver is checked.
TEST(Limits, LoadsOnANet)
{
    Limits f("reg2reg");
    constrain(f);
    f.sdc({"set_max_capacitance 0.05 [get_ports out]", "set_max_fanout 1 [get_pins g1/A]", "set_max_capacitance 0.04 [get_ports a]"});
    const auto out = f.check("r3/Q", LimitKind::max_capacitance);
    ASSERT_TRUE(out);
    EXPECT_NEAR(out->limit, 0.05 * pf, 1e-24);
    EXPECT_EQ(out->source, LimitSource::pin);
    EXPECT_EQ(out->on, f.netlist->find_pin("out"));
    const auto q1 = f.check("r1/Q", LimitKind::max_fanout);
    ASSERT_TRUE(q1);
    EXPECT_EQ(q1->actual, 2);
    EXPECT_EQ(q1->slack(), -1);
    EXPECT_NEAR(f.limit("a", LimitKind::max_capacitance), 0.04 * pf, 1e-24);
    // A cell's is for the nets it drives.
    f.sdc({"set_max_capacitance 0.01 [get_cells g1]"});
    EXPECT_NEAR(f.limit("g1/Z", LimitKind::max_capacitance), 0.01 * pf, 1e-24);
    EXPECT_NEAR(f.limit("r1/Q", LimitKind::max_capacitance), 0.1 * pf, 1e-24);
}

// Liberty's fanout_load, or its default, for pins; for ports set_fanout_load,
// else set_port_fanout_number, else one.
TEST(Limits, Fanout)
{
    std::string library = sized_library("big", "X4", 1);
    library = replaced(library, "default_fanout_load : 1;", "default_fanout_load : 1.5;\n  default_max_fanout : 7;");
    library = replaced(library, "pin (D) {", "pin (D) {\n fanout_load : 2.25;");
    library = replaced(library, "pin (A) {", "pin (A) {\n max_transition : 0.3;");
    Limits f("fans", R"(
module fans (clk, a, x, y);
  input clk, a;
  output x, y;
  wire n;
  INV_X1 u (.A(a), .Z(n));
  INV_X1 v (.A(n), .Z(y));
  DFF_X1 r (.D(n), .CK(clk), .Q(x));
endmodule
)",
             {library});
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk", "set_max_fanout 3 [get_ports a]"});
    EXPECT_EQ(f.check("a", LimitKind::max_fanout)->actual, 1);
    EXPECT_FALSE(f.check("u/Z", LimitKind::max_fanout));
    f.sdc({"set_max_fanout 3 [current_design]"});
    EXPECT_EQ(f.check("u/Z", LimitKind::max_fanout)->actual, 2);
    // Cells changed after linking: their own library's values.
    f.swap("v", "INV_X4");
    f.swap("r", "DFF_X4");
    f.swap("u", "INV_X4");
    EXPECT_EQ(f.check("u/Z", LimitKind::max_fanout)->actual, 1.5 + 2.25);
    EXPECT_EQ(f.check("u/Z", LimitKind::max_fanout)->limit, 3);
    EXPECT_NEAR(f.limit("u/A", LimitKind::max_transition), 0.3 * 0.8 / 0.6 * ns, 1e-18);
    STA_DELETE(f, drv_limit, drv_limits, all_objects);
    const auto fallback = f.check("u/Z", LimitKind::max_fanout);
    ASSERT_TRUE(fallback);
    EXPECT_EQ(fallback->limit, 7);
    EXPECT_EQ(fallback->source, LimitSource::library_default);

    f.sdc({"set_max_fanout 3 [current_design]"});
    EXPECT_EQ(f.check("r/Q", LimitKind::max_fanout)->actual, 1);
    f.sdc({"set_port_fanout_number 4 [get_ports x]"});
    EXPECT_EQ(f.check("r/Q", LimitKind::max_fanout)->actual, 4);
    f.sdc({"set_fanout_load 2.5 [get_ports x]"});
    EXPECT_EQ(f.check("r/Q", LimitKind::max_fanout)->actual, 2.5);
}

// The limits of another cell, and a library pin's own min_capacitance.
TEST(Limits, FollowTheCell)
{
    std::string library = replaced(sized_library("big", "X4", 1), "max_capacitance : 0.1;", "max_capacitance : 0.04;\n min_capacitance : 0.003;\n max_transition : 0.2;");
    Limits f("reg2reg", {}, {library});
    constrain(f);
    EXPECT_NEAR(f.limit("g1/Z", LimitKind::max_capacitance), 0.1 * pf, 1e-24);
    EXPECT_FALSE(f.check("g1/Z", LimitKind::min_capacitance));
    f.swap("g1", "NAND2_X4");
    EXPECT_NEAR(f.limit("g1/Z", LimitKind::max_capacitance), 0.04 * pf, 1e-24);
    const auto least = f.check("g1/Z", LimitKind::min_capacitance);
    ASSERT_TRUE(least);
    EXPECT_NEAR(least->limit, 0.003 * pf, 1e-24);
    EXPECT_NEAR(least->slack(), least->actual - 0.003 * pf, 1e-24);
    const auto slew = f.check("g1/Z", LimitKind::max_transition);
    EXPECT_NEAR(slew->limit, 0.2 * 0.8 / 0.6 * ns, 1e-18);
    EXPECT_EQ(slew->source, LimitSource::library);
}

// The limits of the cell that drives a port, unless -no_design_rule.
TEST(Limits, DrivingCell)
{
    Limits f("reg2reg");
    constrain(f);
    EXPECT_FALSE(f.check("a", LimitKind::max_capacitance));
    f.sdc({"set_driving_cell -lib_cell INV_X1 [get_ports a]"});
    const auto c = f.check("a", LimitKind::max_capacitance);
    ASSERT_TRUE(c);
    EXPECT_NEAR(c->limit, 0.1 * pf, 1e-24);
    EXPECT_EQ(c->source, LimitSource::driving_cell);
    EXPECT_NEAR(f.limit("a", LimitKind::max_transition), 0.5 * 0.8 / 0.6 * ns, 1e-18);
    f.sdc({"set_driving_cell -lib_cell INV_X1 -no_design_rule [get_ports a]"});
    EXPECT_FALSE(f.check("a", LimitKind::max_capacitance));
    // Another drive in its place.
    f.sdc({"set_driving_cell -lib_cell INV_X1 [get_ports a]", "set_input_transition 0.1 [get_ports a]"});
    EXPECT_FALSE(f.check("a", LimitKind::max_capacitance));
}

// Pins without a real transition or load to check.
TEST(Limits, NotChecked)
{
    Limits f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_max_transition 0.4 [current_design]"});
    const auto ideal = [&](const std::string &pin) { return f.checks().ideal[f.netlist->find_pin(pin)] != 0; };
    // An ideal clock's network.
    EXPECT_TRUE(ideal("ckb/Z") && ideal("r1/CK") && ideal("clk"));
    EXPECT_FALSE(ideal("r1/Q"));
    EXPECT_FALSE(f.check("ckb/Z", LimitKind::max_capacitance));
    f.sdc({"set_propagated_clock clk"});
    EXPECT_FALSE(ideal("ckb/Z"));
    EXPECT_TRUE(f.check("ckb/Z", LimitKind::max_capacitance) && f.check("r1/CK", LimitKind::max_transition));
    // An ideal net.
    EXPECT_TRUE(f.check("r1/Q", LimitKind::max_capacitance));
    f.sdc({"set_ideal_network -no_propagate [get_nets q1]"});
    EXPECT_FALSE(f.check("r1/Q", LimitKind::max_capacitance));
    EXPECT_TRUE(ideal("r1/Q") && ideal("g1/A"));
    // Constants: they never switch, but have a fanout.
    f.sdc({"set_max_fanout 5 [current_design]"});
    EXPECT_FALSE(f.check("tie/Z", LimitKind::max_capacitance));
    EXPECT_FALSE(f.check("g2/A2", LimitKind::max_transition));
    EXPECT_TRUE(f.check("tie/Z", LimitKind::max_fanout));
}

// A block has no transition or load of its own, and its limit isn't dropped silently.
TEST(Limits, HierarchicalCell)
{
    Limits f("hier");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_propagated_clock clk", "set_max_transition 0.01 [get_cells u_mid1]"});
    EXPECT_NE(f.limit("u_mid1/u_buf/Z", LimitKind::max_transition), 0.01 * ns);
    EXPECT_GT(f.reported("STA-SRC-011"), 0u);
}

TEST(Limits, FailuresOnly)
{
    Limits f("reg2reg");
    constrain(f);
    EXPECT_TRUE(f.checks(false).checks.empty());
    f.sdc({"set_max_capacitance 0.0001 [get_pins g1/Z]"});
    const LimitChecks some = f.checks(false);
    ASSERT_EQ(some.checks.size(), 1u);
    EXPECT_EQ(some.checks[0].pin, f.netlist->find_pin("g1/Z"));
    EXPECT_EQ(some.worst[1], some.checks[0].slack());
    EXPECT_EQ(some.limited, f.checks().limited);
}

// A limit whose object is deleted says so, and is nobody else's.
TEST(Limits, LostObjects)
{
    Limits f("reg2reg");
    constrain(f);
    f.sdc({"set_max_transition 0.01 [get_cells g1]", "set_max_transition 0.3 [concat [get_cells g1] [get_cells g2]]"});
    EXPECT_NEAR(f.limit("g2/Z", LimitKind::max_transition), 0.3 * ns, 1e-18);
    EXPECT_EQ(f.reported("STA-SRC-011"), 0u);
    {
        le::ext::WriteView view = f.session.write("cut");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "g1")));
    }
    EXPECT_NEAR(f.limit("g2/Z", LimitKind::max_transition), 0.3 * ns, 1e-18);
    EXPECT_FALSE(f.check("r3/D", LimitKind::max_transition));
    EXPECT_GT(f.reported("STA-SRC-011"), 0u);
    // Its net has no driver now: nothing to check there.
    f.sdc({"set_max_transition 0.0001 [current_design]"});
    for (const LimitCheck &c : f.checks().checks)
        EXPECT_TRUE(std::isfinite(c.slack())) << c.pin;
}

TEST(ReportLimits, Report)
{
    Limits f("reg2reg");
    constrain(f);
    f.sdc({"set_max_transition 0.02 [get_clocks clk]", "set_max_capacitance 0.002 [get_ports a]", "set_max_fanout 2 [current_design]"});
    EXPECT_EQ(f.report({"-count", "3"}), R"(sta_limits -count 3
Design reg2reg, scenario default, times in ns, loads in pF
sta 0.1.0, 2026-01-02 03:04:05

Summary
===================================
Fail    Checked  Worst slack  Limit
===================================
13      24       -0.040       max_transition
 0       7        0.001       max_capacitance
 0       0            -       min_capacitance
 1      11           -1       max_fanout
===================================

max_transition: 13 fail
==================================================
Slack   Actual  Limit   Edge  Limit from       Pin
==================================================
-0.040  0.060   0.020   rise  clock clk        g2/Z
-0.040  0.060   0.020   rise  clock clk        r3/D
-0.034  0.054   0.020   rise  clock clk        ckb/Z
==================================================

10 more; -count shows more of them

max_fanout: 1 fails
============================================
Slack   Actual  Limit   Limit from       Pin
============================================
-1      3       2       design           ckb/Z
============================================

)");
    EXPECT_EQ(f.report({"-kinds", "max_fanout", "-with_passing", "-count", "2"}), R"(sta_limits -kinds max_fanout -with_passing -count 2
Design reg2reg, scenario default, times in ns, loads in pF
sta 0.1.0, 2026-01-02 03:04:05

Summary
===================================
Fail    Checked  Worst slack  Limit
===================================
1       11       -1           max_fanout
===================================

max_fanout: 1 fails
============================================
Slack   Actual  Limit   Limit from       Pin
============================================
-1      3       2       design           ckb/Z
 0      2       2       design           rst_n
============================================

9 more; -count shows more of them

)");
    EXPECT_FALSE(f.report({"-count", "0"}).contains("Limit from"));
    EXPECT_FALSE(f.report({}).contains("Not checked"));
    f.sdc({"set_ideal_network -no_propagate [get_nets q1]"});
    EXPECT_TRUE(f.report({}).contains("\nNot checked: 3 pins on ideal nets or the networks of ideal clocks.\n")) << f.report({});
    EXPECT_EQ(f.refused({"-count", "-1"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-kinds", "slew"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-kinds", ""}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-digits", "16"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-scenarios", "nope"}), "STA-SCN-005");
}

// Each pin once, with its worst scenario; not those with drv off.
TEST(ReportLimits, Scenarios)
{
    Limits f("reg2reg");
    constrain(f);
    le::StaScenarioId second;
    {
        le::ext::WriteView view = f.session.write("second");
        const auto mode = *sta::model::ensure_mode(view, "tight");
        second = view.create_sta_scenario(sta::model::default_scenario("tight", mode, view.root().get_sta_scenario(f.scenario)->corner)).value();
        f.mode = mode;
    }
    f.sdc({"set_max_capacitance 0.001 [get_pins g1/Z]", "set_max_capacitance 0.00001 [get_pins g2/Z]"});
    f.mode = [&] { const le::ext::ReadView view = f.session.read(); return view.root().get_sta_scenario(f.scenario)->mode; }();
    f.sdc({"set_max_capacitance 0.0001 [get_pins g1/Z]"});
    EXPECT_EQ(f.report({"-kinds", "max_capacitance"}), R"(sta_limits -kinds max_capacitance
Design reg2reg, scenarios default, tight, times in ns, loads in pF
sta 0.1.0, 2026-01-02 03:04:05

Summary
===================================
Fail    Checked  Worst slack  Limit
===================================
2       6        -0.002       max_capacitance
===================================

max_capacitance: 2 fail
============================================================
Slack   Actual  Limit   Edge  Limit from       Scenario  Pin
============================================================
-0.002  0.002   0.000   rise  pin g1/Z         default   g1/Z
-0.001  0.002   0.000   rise  pin g2/Z         tight     g2/Z
============================================================

)");
    ASSERT_TRUE(f.session.write("off").update_sta_scenario(second, {.drv = false}));
    const std::string one = f.report({"-kinds", "max_capacitance"});
    EXPECT_TRUE(one.contains("Not checked (drv is off): tight\n")) << one;
    EXPECT_FALSE(one.contains("g2/Z")) << one;
    EXPECT_EQ(f.refused({"-scenarios", "tight"}), "STA-RPT-007");
}
