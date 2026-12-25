// The libraries' no-change checks (STA-065, plan §5.8.7): data that must hold still
// through a pulse of the clock, by hand.

#include "check_fixture.hpp"

#include "report/paths.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace
{
    using namespace sta::test;

    // H is high around each high pulse of CK, L low around each low one.
    const char *const library = R"(library (still) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  slew_lower_threshold_pct_rise : 20; slew_upper_threshold_pct_rise : 80; slew_lower_threshold_pct_fall : 20; slew_upper_threshold_pct_fall : 80;
  lu_table_template (t) { variable_1 : related_pin_transition; index_1 ("0, 1"); }
  cell (STILL_X1) {
    pin (CK) { direction : input; clock : true; capacitance : 0.002; }
    pin (H) { direction : input; capacitance : 0.002;
      timing () { related_pin : "CK"; timing_type : nochange_high_high; rise_constraint (t) { values ("0.03, 0.13"); } fall_constraint (scalar) { values ("0.05"); } } }
    pin (L) { direction : input; capacitance : 0.002;
      timing () { related_pin : "CK"; timing_type : nochange_low_low; rise_constraint (scalar) { values ("0.02"); } fall_constraint (scalar) { values ("0.04"); } } }
  }
}
)";
    const char *const design = R"(
module STILL_X1 (CK, H, L);
  input CK, H, L;
endmodule
module quiet (clk, d);
  input clk, d;
  wire k, a;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  DFF_X1 r (.D(d), .CK(k), .Q(a));
  STILL_X1 s (.CK(k), .H(a), .L(a));
endmodule
)";

    struct NoChange : Checks
    {
        NoChange() : Checks("quiet", design, {library})
        {
            sdc({"create_clock -name clk -period 2 -waveform {0 0.8} [get_ports clk]", "set_propagated_clock clk", "set_timing_derate -late 1.1", "set_timing_derate -early 0.9",
                 "set_timing_derate -late -cell_check 1.2"});
        }
        double at_clock(int mm, int edge)
        {
            const auto a = arrivals();
            const auto &n = a->network();
            return a->arrival(0, n.point(0, n.graph().vertex(netlist->find_pin("s/CK"), false)), mm, edge, edge);
        }
        double data(const char *pin, int mm, int rf)
        {
            const Arrivals &a = slacks().arrivals();
            for (const Arrival &x : a.at(a.graph().vertex(netlist->find_pin(pin), false)))
                if (is_set(x.v[mm][rf]))
                    return x.v[mm][rf];
            ADD_FAILURE() << pin;
            return 0;
        }
    };
}

// One transition before the pulse, the other after it.
TEST(NoChange, AroundThePulse)
{
    NoChange f;
    const auto setups = f.at("s/H", CheckKind::nochange_setup), holds = f.at("s/H", CheckKind::nochange_hold);
    ASSERT_EQ(setups.size(), 1u);
    ASSERT_EQ(holds.size(), 1u);
    const Check &setup = setups.front(), &hold = holds.front();
    const auto a = f.arrivals();
    const double slew = a->delays_ptr()->slew(setup.clock_vertex, early, rise) * 0.6;
    EXPECT_EQ(setup.rf, rise);
    expect_near(setup.relation, 2 * ns);
    expect_near(setup.value, (0.03 * ns + 0.1 * slew) * 1.2);
    expect_near(setup.slack(), 2 * ns + f.at_clock(early, rise) - setup.value - f.data("s/H", late, rise));
    // Launched at 0, not to fall before the pulse from 0 to 0.8 has ended.
    EXPECT_EQ(hold.rf, fall);
    expect_near(hold.relation, 0.8 * ns);
    expect_near(hold.slack(), f.data("s/H", early, fall) - 0.8 * ns - f.at_clock(late, fall) - hold.value);
    // Low from before the fall at 0.8 to after the rise at 2.
    const auto low = f.at("s/L", CheckKind::nochange_setup), low_end = f.at("s/L", CheckKind::nochange_hold);
    ASSERT_EQ(low.size(), 1u);
    ASSERT_EQ(low_end.size(), 1u);
    EXPECT_EQ(low.front().rf, fall);
    expect_near(low.front().relation, 0.8 * ns);
    expect_near(low.front().slack(), 0.8 * ns + f.at_clock(early, fall) - 0.04 * 1.2 * ns - f.data("s/L", late, fall));
    EXPECT_EQ(low_end.front().rf, rise);
    expect_near(low_end.front().relation, 0);
    expect_near(low_end.front().slack(), f.data("s/L", early, rise) - f.at_clock(late, rise) - low_end.front().value);
    // Part of the slack, and nothing of it left out.
    const Slacks &s = f.slacks();
    EXPECT_EQ(s.group_name(setup.group), "clk");
    expect_near(s.slack(setup.endpoint, early), hold.slack());
    EXPECT_EQ(f.reported("STA-SRC-022"), 0u);
}

// Each thing a check depends on, changed alone between two reads of kept results.
TEST(NoChange, FollowsEachDependency)
{
    NoChange f;
    const auto see = [&] { return std::pair(f.slack("s/H", CheckKind::nochange_setup), f.slack("s/H", CheckKind::nochange_hold)); };
    const auto base = see();
    for (const char *command : {"set_load 0.05 [get_nets k]", "set_load 0.05 [get_nets a]", "set_input_transition 0.3 [get_ports clk]", "set_clock_uncertainty 0.1 clk",
                                "create_clock -name clk -period 2 -waveform {0 1.1} [get_ports clk]", "set_multicycle_path 2 -setup -rise_to [get_clocks clk]",
                                "set_timing_derate -late -cell_check 1.5"})
    {
        SCOPED_TRACE(command);
        f.sdc({command});
        const auto changed = see();
        EXPECT_NE(changed, base);
        f.undo();
        EXPECT_EQ(see(), base);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_EQ(see(), changed);
        f.undo();
    }
    f.sdc({"set_disable_timing [get_cells s]"});
    EXPECT_TRUE(f.at("s/H", CheckKind::nochange_setup).empty());
    f.undo();
    ASSERT_TRUE(f.session.write().update_sta_scenario(f.scenario, {.hold = false}));
    EXPECT_TRUE(f.at("s/H", CheckKind::nochange_hold).empty());
    EXPECT_FALSE(f.at("s/H", CheckKind::nochange_setup).empty());
}

TEST(NoChange, Report)
{
    NoChange f;
    const le::ext::ReadView view = f.session.read();
    const auto text = sta::report::report_paths(*f.engine, view, std::vector<std::string>{"-check", "hold"}, "2026-01-02 03:04:05");
    ASSERT_TRUE(text) << text.error().text;
    EXPECT_TRUE(text->contains("Check:    no-change hold\n")) << *text;
}
