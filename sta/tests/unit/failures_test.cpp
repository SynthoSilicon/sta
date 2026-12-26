// sta_failures and sta_summary (STA-071, plan §5.13.3), and what they count: each
// endpoint's worst slack by class of check.

#include "report_fixture.hpp"

#include "report/failures.hpp"
#include "report/limits.hpp"
#include "report/paths.hpp"
#include "report/summary.hpp"
#include "search/paths.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;
    struct Failures : TextReports
    {
        using TextReports::TextReports;

        std::string failures(const std::vector<std::string> &args = {}) { return text(sta::report::failures, args); }
        std::string summary(const std::vector<std::string> &args = {}) { return text(sta::report::summary, args); }

        std::size_t failed = 0; // of those expect_classes() saw

        // class_slacks() against every endpoint's worst path of each class.
        std::size_t expect_classes()
        {
            const Slacks &s = slacks();
            using Key = std::tuple<VertexId, int, CheckClass>;
            std::map<Key, double> expected, found;
            for (const TimingPath &p : find_paths(s, {.by_class = true, .max_paths = std::numeric_limits<std::size_t>::max()}))
            {
                double &x = expected.try_emplace({p.check.endpoint, p.check.mm, check_class(s.arrivals().graph(), p.check)}, p.slack()).first->second;
                x = std::min(x, p.slack());
            }
            const auto all = class_slacks(s, &engine->executor(), &engine->messages());
            for (const ClassSlack &c : all)
                EXPECT_TRUE(found.emplace(Key{c.endpoint, c.mm, c.check}, c.slack).second) << "twice";
            EXPECT_EQ(all.size(), expected.size());
            for (const auto &[key, slack] : expected)
            {
                const auto at = found.find(key);
                if (at == found.end())
                    ADD_FAILURE() << "missing at " << s.arrivals().graph().netlist().pin_name(s.arrivals().graph().vertices()[std::get<0>(key)].pin);
                else
                    EXPECT_NEAR(at->second, slack, 1e-18);
            }
            // The same without threads.
            const auto alone = class_slacks(s);
            EXPECT_TRUE(std::ranges::equal(all, alone, [](const ClassSlack &a, const ClassSlack &b)
                                           { return a.endpoint == b.endpoint && a.mm == b.mm && a.check == b.check && a.slack == b.slack; }));
            // And those that fail alone.
            std::vector<ClassSlack> failing;
            std::ranges::copy_if(all, std::back_inserter(failing), [](const ClassSlack &c) { return c.slack < 0; });
            EXPECT_TRUE(std::ranges::equal(failing, class_slacks(s, &engine->executor(), &engine->messages(), true), [](const ClassSlack &a, const ClassSlack &b)
                                           { return a.endpoint == b.endpoint && a.mm == b.mm && a.check == b.check && a.slack == b.slack; }));
            failed += failing.size();
            return expected.size();
        }
    };

    void constrain(Failures &f)
    {
        f.sdc({"create_clock -name clk -period 0.25 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.05 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]",
               "set_output_delay 0.1 -clock clk [get_ports out]"});
    }
}

// One path group with checks of several classes at one pin, or at different ones.
TEST(ClassSlacks, AsFoundPaths)
{
    Failures f("reg2reg");
    constrain(f);
    EXPECT_GT(f.expect_classes(), 5u);
    f.sdc({"group_path -name all -to [concat [get_pins r1/RN] [get_pins r1/D] [get_pins r3/D]]"});
    EXPECT_GT(f.expect_classes(), 5u);
    // Data against data at a register's own data pin, in its group.
    f.sdc({"set_data_check -from [get_pins r2/D] -to [get_pins r1/D] 0.02"});
    const std::size_t before = f.expect_classes();
    // And with hold off: nothing of it comes back.
    ASSERT_TRUE(f.session.write("off").update_sta_scenario(f.scenario, {.hold = false}));
    EXPECT_GT(f.failed, 5u);
    EXPECT_LT(class_slacks(f.slacks()).size(), before);
    for (const ClassSlack &c : class_slacks(f.slacks()))
        EXPECT_EQ(c.mm, late);
}

TEST(ClassSlacks, NothingChecked)
{
    Failures f("reg2reg");
    EXPECT_TRUE(class_slacks(f.slacks()).empty());
}

TEST(ReportFailures, Report)
{
    Failures f("reg2reg");
    constrain(f);
    f.sdc({"set_max_fanout 2 [current_design]", "set_min_pulse_width -high 0.2 [get_clocks clk]"});
    EXPECT_EQ(f.failures({"-count", "2"}), R"(sta_failures -count 2
Design reg2reg, scenario default, times in ns, loads in pF
sta 0.1.0, 2026-01-02 03:04:05

Summary
=================================================
Fail    Checked  Worst slack  Total   Unit  Check
=================================================
1        4       -0.017       -0.017  ns    setup
0        2        0.202        0.000  ns    recovery
0        4        0.007        0.000  ns    hold
2        2       -0.021       -0.043  ns    removal
3        3       -0.079               ns    high pulse width
0        6        0.606               ns    max_transition
0        6        0.095               pF    max_capacitance
1       11           -1                     max_fanout
=================================================

Nothing to check: clock gating setup, data setup, no-change setup, clock gating hold, data hold, no-change hold, low pulse width, minimum period, largest skew, min_capacitance.

setup: 1 fails
==============================
Slack   Group  Start       End
==============================
-0.017  clk    r1/CK rise  r3/D rise
==============================

removal: 2 fail
===================================
Slack   Group       Start       End
===================================
-0.021  auto_async  rst_n fall  r1/RN fall
-0.021  auto_async  rst_n fall  r3/RN fall
===================================

high pulse width: 3 fail
=========================================================================================
Slack   Actual  Minimum  Ideal   Starts  Ends    Credit  Jitter  Minimum from  Clock  Pin
=========================================================================================
-0.079  0.121   0.200    0.125   0.041   0.037   0.000   0.000   clock         clk    r1/CK
-0.079  0.121   0.200    0.125   0.041   0.037   0.000   0.000   clock         clk    r2/CK
=========================================================================================

1 more; -count shows more of them

max_fanout: 1 fails
============================================
Slack   Actual  Limit   Limit from       Pin
============================================
-1      3       2       design           ckb/Z
============================================

)");
}

// The numbers are those of the reports of one kind.
TEST(ReportFailures, AsOtherReports)
{
    Failures f("reg2reg");
    constrain(f);
    const std::string all = f.failures({"-count", "100"});
    const std::string paths = f.text(sta::report::report_paths, {"-list", "-slack_below", "0", "-count", "100"});
    for (const char *end : {"  r3/D", "  out ", "  r1/D"})
        EXPECT_EQ(all.contains(end), paths.contains(end)) << end;
    EXPECT_FALSE(f.failures({"-count", "0"}).contains("Start"));
}

// An endpoint that fails in two scenarios counts once, with the worse.
TEST(ReportFailures, Scenarios)
{
    Failures f("reg2reg");
    constrain(f);
    f.second("slower");
    f.sdc({"create_clock -name clk -period 0.24 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.05 -clock clk [get_ports a]"});
    EXPECT_EQ(f.failures({"-count", "2"}), R"(sta_failures -count 2
Design reg2reg, scenarios default, slower, times in ns, loads in pF
sta 0.1.0, 2026-01-02 03:04:05

Summary
=================================================
Fail    Checked  Worst slack  Total   Unit  Check
=================================================
1       4        -0.027       -0.027  ns    setup
0       2         0.202        0.000  ns    recovery
0       4         0.007        0.000  ns    hold
2       2        -0.021       -0.043  ns    removal
0       6         0.606               ns    max_transition
0       6         0.095               pF    max_capacitance
=================================================

Nothing to check: clock gating setup, data setup, no-change setup, clock gating hold, data hold, no-change hold, high pulse width, low pulse width, minimum period, largest skew, min_capacitance, max_fanout.

setup: 1 fails
========================================
Slack   Group  Scenario  Start       End
========================================
-0.027  clk    slower    r1/CK rise  r3/D rise
========================================

removal: 2 fail
=============================================
Slack   Group       Scenario  Start       End
=============================================
-0.021  auto_async  default   rst_n fall  r1/RN fall
-0.021  auto_async  default   rst_n fall  r3/RN fall
=============================================

)");
    EXPECT_EQ(f.summary(), R"(sta_summary
Design reg2reg, scenarios default, slower, times in ns
sta 0.1.0, 2026-01-02 03:04:05

Scenarios
=======================================================================================
Setup slack  Total   Fail  Hold slack  Total   Fail  Pulses  Limits  Glitches  Scenario
=======================================================================================
-0.017       -0.017  1     -0.021      -0.043  2     -       0       -         default
-0.027       -0.027  1      0.007       0.000  0     -       0       -         slower
-0.027       -0.027  1     -0.021      -0.043  2                               (each endpoint's worst of all)
=======================================================================================

Path groups in default
=================================================================================
Setup slack  Total   Fail  Checked  Hold slack  Total   Fail  Checked  Path group
=================================================================================
-0.017       -0.017  1     4         0.007       0.000  0     4        clk
 0.202        0.000  0     2        -0.021      -0.043  2     2        auto_async
=================================================================================

Path groups in slower
=================================================================================
Setup slack  Total   Fail  Checked  Hold slack  Total   Fail  Checked  Path group
=================================================================================
-0.027       -0.027  1     2         0.007       0.000  0     2        clk
=================================================================================

)");
}

// Nothing to check, nothing that fails, and analyses that are off.
TEST(ReportFailures, Nothing)
{
    Failures f("reg2reg");
    const std::string none = f.failures();
    EXPECT_TRUE(none.contains("\nNothing to check: setup, recovery, ")) << none;
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]"});
    const std::string passes = f.failures();
    EXPECT_FALSE(passes.contains(" fail")) << passes;
    ASSERT_TRUE(f.session.write("off").update_sta_scenario(f.scenario, {.hold = false, .drv = false}));
    const std::string off = f.failures();
    EXPECT_TRUE(off.contains("\nLimits not checked (drv is off): default\n")) << off;
    EXPECT_TRUE(off.contains("Nothing to check: ") && off.contains(", hold, ")) << off;
    EXPECT_FALSE(off.contains("max_transition")) << off;
    const std::string summary = f.summary();
    EXPECT_FALSE(summary.contains("nan") || summary.contains("inf")) << summary;
    EXPECT_TRUE(Failures("reg2reg").summary().ends_with("\nNo path is checked.\n\n"));
}

TEST(ReportFailures, Refused)
{
    Failures f("reg2reg");
    constrain(f);
    EXPECT_EQ(f.refused(sta::report::failures, {"-count", "-1"}), "STA-RPT-001");
    EXPECT_EQ(f.refused(sta::report::failures, {"-digits", "16"}), "STA-RPT-001");
    EXPECT_EQ(f.refused(sta::report::failures, {"-scenarios", "nope"}), "STA-SCN-005");
    EXPECT_EQ(f.refused(sta::report::summary, {"-digits", "-1"}), "STA-RPT-001");
    EXPECT_EQ(f.refused(sta::report::summary, {"-scenarios", ""}), "STA-RPT-001");
}

TEST(ReportSummary, Report)
{
    Failures f("reg2reg");
    constrain(f);
    EXPECT_EQ(f.summary(), R"(sta_summary
Design reg2reg, scenario default, times in ns
sta 0.1.0, 2026-01-02 03:04:05

Scenarios
=======================================================================================
Setup slack  Total   Fail  Hold slack  Total   Fail  Pulses  Limits  Glitches  Scenario
=======================================================================================
-0.017       -0.017  1     -0.021      -0.043  2     -       0       -         default
=======================================================================================

Path groups
=================================================================================
Setup slack  Total   Fail  Checked  Hold slack  Total   Fail  Checked  Path group
=================================================================================
-0.017       -0.017  1     4         0.007       0.000  0     4        clk
 0.202        0.000  0     2        -0.021      -0.043  2     2        auto_async
=================================================================================

)");
}
