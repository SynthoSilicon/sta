// Data checked against data (STA-065, plan §5.8.7): set_data_check and the
// libraries' non-sequential checks, by hand from the arrivals at the two pins.

#include "path_listing.hpp"

#include "model/analysis.hpp"
#include "report/paths.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;

    // Two registers' data, one a gate later, at two gates; and a cell whose A has to
    // hold still around its EN.
    const char *const library = R"(library (nonseq) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (HOLDER_X1) {
    pin (EN) { direction : input; capacitance : 0.002; }
    pin (A) { direction : input; capacitance : 0.002;
      timing () { related_pin : "EN"; timing_type : non_seq_setup_rising; rise_constraint (scalar) { values ("0.03"); } fall_constraint (scalar) { values ("0.05"); } }
      timing () { related_pin : "EN"; timing_type : non_seq_hold_falling; rise_constraint (scalar) { values ("0.02"); } fall_constraint (scalar) { values ("0.01"); } } }
  }
}
)";
    const char *const design = R"(
module HOLDER_X1 (EN, A);
  input EN, A;
endmodule
module pair (clk, c2, d, e, y, z);
  input clk, c2, d, e;
  output y, z;
  wire k, a, b, m, n;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  DFF_X1 r2 (.D(d), .CK(k), .Q(b));
  DFF_X1 r3 (.D(d), .CK(c2), .Q(n));
  INV_X1 i (.A(b), .Z(m));
  BUF_X1 u (.A(a), .Z(y));
  BUF_X1 v (.A(m), .Z(z));
  BUF_X1 w (.A(n));
  HOLDER_X1 h (.A(a), .EN(m));
endmodule
)";
    const char *const clock = "create_clock -name clk -period 2 [get_ports clk]";

    struct DataChecks : Paths
    {
        DataChecks() : Paths("pair", design, {library})
        {
            sdc({clock, "set_propagated_clock clk", "set_timing_derate -late 1.1", "set_timing_derate -early 0.9"});
        }
        using Paths::Paths;

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(sta::model::set_option(view, name, value));
        }
        void undo() { ASSERT_TRUE(session.write().undo()); }
        std::vector<Check> at(const char *pin, CheckKind kind)
        {
            std::vector<Check> out;
            const Slacks &s = slacks();
            s.for_each_check(s.arrivals().graph().vertex(netlist->find_pin(pin), false),
                             [&](const Check &c)
                             {
                                 if (c.kind == kind)
                                     out.push_back(c);
                             });
            return out;
        }
        Check worst(const char *pin, CheckKind kind)
        {
            const auto all = at(pin, kind);
            EXPECT_FALSE(all.empty()) << pin;
            return all.empty() ? Check{} : *std::ranges::min_element(all, {}, &Check::slack);
        }
        double slack(const char *pin, CheckKind kind) { return worst(pin, kind).slack(); }
        // What the clock's rising edge launches.
        double arrival(const char *pin, int mm, int rf)
        {
            const Arrivals &a = slacks().arrivals();
            for (const Arrival &x : a.at(a.graph().vertex(netlist->find_pin(pin), false)))
                if (is_set(x.v[mm][rf]))
                    return x.v[mm][rf];
            ADD_FAILURE() << pin;
            return 0;
        }
        double first(const char *pin) { return std::min(arrival(pin, early, rise), arrival(pin, early, fall)); }
        double last(const char *pin) { return std::max(arrival(pin, late, rise), arrival(pin, late, fall)); }
    };
}

// Setup before the other data launched by the same edge; hold after that of the
// edge before.
TEST(DataChecks, SetupAndHold)
{
    DataChecks f;
    EXPECT_TRUE(f.at("u/A", CheckKind::data_setup).empty());
    f.sdc({"set_data_check -from [get_pins v/A] -to [get_pins u/A] -setup 0.04", "set_data_check -from [get_pins v/A] -to [get_pins u/A] -hold 0.03"});
    const Check setup = f.worst("u/A", CheckKind::data_setup), hold = f.worst("u/A", CheckKind::data_hold);
    expect_near(setup.slack(), f.first("v/A") - 0.04 * ns - f.last("u/A"));
    EXPECT_EQ(setup.relation, 0);
    EXPECT_EQ(setup.against, f.slacks().arrivals().graph().vertex(f.netlist->find_pin("v/A"), false));
    EXPECT_EQ(setup.clock_vertex, sta::graph::none);
    expect_near(hold.slack(), f.first("u/A") - (f.last("v/A") - 2 * ns + 0.03 * ns));
    // It is part of the slack, in the group of the other data's clock.
    const Slacks &s = f.slacks();
    expect_near(s.summary(late).worst, setup.slack());
    EXPECT_EQ(s.group_name(setup.group), "clk");
    expect_near(s.slack(setup.endpoint, late), setup.slack());
    // The path to it.
    PathQuery q{.to = f.set({"u/A"}), .setup = true, .hold = false};
    const auto paths = find_paths(s, q);
    ASSERT_EQ(paths.size(), 1u);
    expect_near(paths.front().slack(), setup.slack());
    EXPECT_TRUE(paths.front().capture_clock.empty());
    // Both with neither option; the later command on the same pins.
    f.sdc({"set_data_check -from [get_pins v/A] -to [get_pins u/A] 0.01"});
    expect_near(f.slack("u/A", CheckKind::data_setup), f.first("v/A") - 0.01 * ns - f.last("u/A"));
    expect_near(f.slack("u/A", CheckKind::data_hold), f.first("u/A") - (f.last("v/A") - 2 * ns + 0.01 * ns));
    ASSERT_TRUE(f.session.write().update_sta_scenario(f.scenario, {.setup = false}));
    EXPECT_TRUE(f.at("u/A", CheckKind::data_setup).empty());
    EXPECT_FALSE(f.at("u/A", CheckKind::data_hold).empty());
}

// A hold multiplier of -1 is for the data of the same edge; other multicycles and
// false paths work as at a register.
TEST(DataChecks, Exceptions)
{
    DataChecks f;
    f.sdc({"set_data_check -from [get_pins v/A] -to [get_pins u/A] 0.03"});
    const double setup = f.slack("u/A", CheckKind::data_setup), hold = f.slack("u/A", CheckKind::data_hold);
    f.sdc({"set_multicycle_path -hold -1 -to [get_pins u/A]"});
    expect_near(f.slack("u/A", CheckKind::data_hold), hold - 2 * ns);
    expect_near(f.slack("u/A", CheckKind::data_setup), setup);
    f.undo();
    f.sdc({"set_multicycle_path 2 -setup -to [get_pins u/A]"});
    expect_near(f.slack("u/A", CheckKind::data_setup), setup + 2 * ns);
    f.undo();
    // In the place of the time between the edges.
    f.sdc({"set_max_delay 0.5 -to [get_pins u/A]"});
    expect_near(f.slack("u/A", CheckKind::data_setup), setup + 0.5 * ns);
    f.undo();
    f.sdc({"set_false_path -to [get_pins u/A]"});
    EXPECT_TRUE(f.at("u/A", CheckKind::data_setup).empty());
}

// Each thing a check depends on, changed alone between two reads of kept results.
TEST(DataChecks, FollowsEachDependency)
{
    DataChecks f;
    f.sdc({"set_data_check -from [get_pins v/A] -to [get_pins u/A] 0.03"});
    const auto see = [&] { return std::pair(f.slack("u/A", CheckKind::data_setup), f.slack("u/A", CheckKind::data_hold)); };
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
    follows("its own value",
            [&]
            {
                le::ext::WriteView view = f.session.write("value");
                ASSERT_TRUE(view.update_sta_data_check(view.root().get_sta_mode_data_checks(f.mode).front(), {.value = 0.05 * ns}));
            });
    follows("another check of the pair", sdc("set_data_check -from [get_pins v/A] -to [get_pins u/A] -setup 0.04"));
    follows("a check from another pin", sdc("set_data_check -from [get_pins i/A] -to [get_pins u/A] 0.03"));
    follows("the other data's delay", sdc("set_load 0.05 [get_nets m]"));
    follows("the other data's clock's delay", sdc("set_load 0.05 [get_nets k]"));
    follows("its own data's delay", sdc("set_load 0.05 [get_nets a]"));
    follows("the period, for hold", sdc("create_clock -name clk -period 3 [get_ports clk]"));
    follows("an uncertainty", sdc("set_clock_uncertainty 0.1 clk"));
    follows("a multicycle", sdc("set_multicycle_path 2 -setup -to [get_pins u/A]"));
    follows("a derate", sdc("set_timing_derate -early 0.8"));
}

TEST(DataChecks, TransitionsAndClock)
{
    DataChecks f;
    f.sdc({"set_data_check -rise_from [get_pins v/A] -fall_to [get_pins u/A] -setup 0.04"});
    expect_near(f.slack("u/A", CheckKind::data_setup), f.arrival("v/A", early, rise) - 0.04 * ns - f.arrival("u/A", late, fall));
    EXPECT_EQ(f.at("u/A", CheckKind::data_setup).size(), 1u);
    f.sdc({"set_data_check -from [get_pins v/A] -to [get_pins i/A] -clock clk -setup 0.02"});
    EXPECT_FALSE(f.at("i/A", CheckKind::data_setup).empty());
    // Not launched by that clock.
    f.sdc({"create_clock -name other -period 3 [get_ports c2]", "set_data_check -from [get_pins v/A] -to [get_pins i/A] -clock other -setup 0.02"});
    EXPECT_EQ(f.at("i/A", CheckKind::data_setup).size(), 4u); // the first command's
    STA_DELETE(f, data_check, data_checks, [](const auto &d) { return d.clock == "clk"; });
    EXPECT_TRUE(f.at("i/A", CheckKind::data_setup).empty());
}

// Between clocks: the other's last edge up to the launch; none when they are kept apart.
TEST(DataChecks, TwoClocks)
{
    DataChecks f;
    f.sdc({"create_clock -name other -period 2 -waveform {0.5 1.5} [get_ports c2]", "set_data_check -from [get_pins w/A] -to [get_pins u/A] -setup 0.04"});
    const Check c = f.worst("u/A", CheckKind::data_setup);
    expect_near(c.relation, -1.5 * ns);
    expect_near(c.slack(), -1.5 * ns + f.first("w/A") - 0.04 * ns - f.last("u/A"));
    EXPECT_EQ(f.slacks().group_name(c.group), "other");
    f.sdc({"set_clock_groups -asynchronous -group clk -group other"});
    EXPECT_TRUE(f.at("u/A", CheckKind::data_setup).empty());
}

// An uncertainty counts as at a register; jitter not between data of one edge.
TEST(DataChecks, UncertaintyAndJitter)
{
    DataChecks f;
    f.sdc({"set_data_check -from [get_pins v/A] -to [get_pins u/A] 0.03"});
    const double setup = f.slack("u/A", CheckKind::data_setup), hold = f.slack("u/A", CheckKind::data_hold);
    f.sdc({"set_clock_uncertainty 0.1 clk"});
    expect_near(f.slack("u/A", CheckKind::data_setup), setup - 0.1 * ns);
    expect_near(f.slack("u/A", CheckKind::data_hold), hold - 0.1 * ns);
    f.undo();
    f.sdc({"set_clock_jitter -clock clk -cycle 0.05"});
    expect_near(f.slack("u/A", CheckKind::data_setup), setup);
    expect_near(f.slack("u/A", CheckKind::data_hold), hold - 0.05 * ns);
}

// The other pin may be on a clock's network.
TEST(DataChecks, AgainstAClock)
{
    DataChecks f;
    f.sdc({"set_data_check -rise_from [get_pins r2/CK] -to [get_pins u/A] -setup 0.04"});
    const auto a = f.arrivals();
    const auto &n = a->network();
    const int p = n.point(0, n.graph().vertex(f.netlist->find_pin("r2/CK"), false));
    expect_near(f.slack("u/A", CheckKind::data_setup), a->arrival(0, p, early, rise, rise) - 0.04 * ns - f.last("u/A"));
}

TEST(DataChecks, Library)
{
    DataChecks f;
    f.sdc({"set_timing_derate -late -cell_check 1.1"});
    const double comes = f.arrival("h/EN", early, rise), falls = f.arrival("h/EN", late, fall);
    expect_near(f.slack("h/A", CheckKind::data_setup),
                std::min(comes - 0.03 * ns * 1.1 - f.arrival("h/A", late, rise), comes - 0.05 * ns * 1.1 - f.arrival("h/A", late, fall)));
    expect_near(f.slack("h/A", CheckKind::data_hold), std::min(f.arrival("h/A", early, rise) - (falls - 2 * ns + 0.02 * ns * f.worst("h/A", CheckKind::data_hold).derate),
                                                               f.arrival("h/A", early, fall) - (falls - 2 * ns + 0.01 * ns * f.worst("h/A", CheckKind::data_hold).derate)));
    const double setup = f.slack("h/A", CheckKind::data_setup);
    // It follows its enable, and is switched off with its cell.
    f.sdc({"set_load 0.05 [get_nets m]"});
    EXPECT_GT(f.slack("h/A", CheckKind::data_setup), setup);
    f.undo();
    expect_near(f.slack("h/A", CheckKind::data_setup), setup);
    f.sdc({"set_disable_timing [get_cells h]"});
    EXPECT_TRUE(f.at("h/A", CheckKind::data_setup).empty());
}

// What isn't checked is said.
TEST(DataChecks, LeftOut)
{
    DataChecks f;
    f.sdc({"set_data_check -from [get_pins v/A] -to [get_pins u/A] 0.03"});
    f.slacks();
    EXPECT_EQ(f.reported("STA-SRC-022"), 0u);
    f.sdc({"set_data_check -from [get_pins w/A] -to [get_pins u/A] 0.03"}); // no clock at c2
    f.slacks();
    EXPECT_EQ(f.reported("STA-SRC-022"), 1u);
    std::string said;
    for (const std::string &line : f.engine->messages().take_output())
        if (line.contains("STA-SRC-022"))
            said = line;
    EXPECT_TRUE(said.contains("data checks between pins without data from a clock (1)")) << said;
}

// One whose -clock is gone is left out, and said.
TEST(DataChecks, ClockGone)
{
    DataChecks f;
    f.sdc({"create_clock -name other -period 2 [get_ports c2]", "set_data_check -from [get_pins w/A] -to [get_pins u/A] -clock other 0.03"});
    EXPECT_FALSE(f.at("u/A", CheckKind::data_setup).empty());
    EXPECT_EQ(f.reported("STA-SRC-011"), 0u);
    STA_DELETE(f, clock, clocks, [](const auto &c) { return c.name == "other"; });
    EXPECT_TRUE(f.at("u/A", CheckKind::data_setup).empty());
    EXPECT_EQ(f.reported("STA-SRC-011"), 1u);
}

TEST(DataChecks, Report)
{
    DataChecks f;
    f.sdc({"set_data_check -rise_from [get_pins v/A] -to [get_pins u/A] -setup 0.04"});
    const le::ext::ReadView view = f.session.read();
    const auto text = sta::report::report_paths(*f.engine, view, std::vector<std::string>{"-digits", "4", "-count", "1"}, "2026-01-02 03:04:05");
    ASSERT_TRUE(text) << text.error().text;
    for (const char *what : {"End:      u/A", "Check:    data setup against v/A rise\n", "same edge of clk\n", " at v/A rise, less the clock's ", "   data setup time of end\n"})
        EXPECT_TRUE(text->contains(what)) << what << " in:\n" << *text;
}
