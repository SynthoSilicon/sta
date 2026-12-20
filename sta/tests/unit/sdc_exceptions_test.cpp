// SDC timing exceptions and path groups (STA-034, plan §5.4.6): the priority
// table, point sets with their order, replacement, group_path, reset_path.

#include "sdc/exceptions.hpp"
#include "sdc_fixture.hpp"

#include <gtest/gtest.h>

namespace
{
    using sta::sdc::ExceptionShape;
    using sta::test::SdcFixture;
    using Kind = le::StaExceptionKind;
    using Role = le::StaPointRole;
    using RF = le::StaRiseFall;

    std::vector<le::StaExceptionPointData> points(SdcFixture &f, std::size_t index)
    {
        le::ext::ReadView view = f.session.read();
        const auto id = view.root().get_sta_mode_exceptions(f.mode)[index];
        std::vector<le::StaExceptionPointData> out;
        for (const auto p : view.root().get_sta_exception_points(id))
            out.push_back(*view.root().get_sta_exception_point(p));
        return out;
    }
}

TEST(SdcExceptions, PriorityTable)
{
    // Kinds: false path > max/min delay > multicycle > group path.
    EXPECT_GT(sta::sdc::kind_priority(Kind::FALSE_PATH), sta::sdc::kind_priority(Kind::MAX_DELAY));
    EXPECT_EQ(sta::sdc::kind_priority(Kind::MAX_DELAY), sta::sdc::kind_priority(Kind::MIN_DELAY));
    EXPECT_GT(sta::sdc::kind_priority(Kind::MIN_DELAY), sta::sdc::kind_priority(Kind::MULTICYCLE));
    EXPECT_GT(sta::sdc::kind_priority(Kind::MULTICYCLE), sta::sdc::kind_priority(Kind::GROUP_PATH));

    // Specificity: from-pin 16, to-pin 8, through 4, from-clock 2, to-clock 1.
    struct Row
    {
        ExceptionShape shape;
        int score;
    };
    const Row rows[] = {
        {{.from_pins = true}, 16},
        {{.to_pins = true}, 8},
        {{.throughs = true}, 4},
        {{.from_clocks = true}, 2},
        {{.to_clocks = true}, 1},
        {{.from_pins = true, .to_clocks = true}, 17},
        {{.from_pins = true, .to_pins = true, .throughs = true, .from_clocks = true, .to_clocks = true}, 31},
    };
    for (const Row &row : rows)
        EXPECT_EQ(sta::sdc::specificity(row.shape), row.score);

    // A false path from a clock beats a multicycle between pins; a more
    // specific multicycle beats an earlier one; ties go to the later command.
    const ExceptionShape fp{.kind = Kind::FALSE_PATH, .from_clocks = true, .sequence = 1};
    const ExceptionShape mcp_pins{.kind = Kind::MULTICYCLE, .from_pins = true, .to_pins = true, .sequence = 2};
    const ExceptionShape mcp_clock{.kind = Kind::MULTICYCLE, .from_clocks = true, .sequence = 3};
    EXPECT_TRUE(sta::sdc::overrides(fp, mcp_pins));
    EXPECT_FALSE(sta::sdc::overrides(mcp_pins, fp));
    EXPECT_TRUE(sta::sdc::overrides(mcp_pins, mcp_clock));
    ExceptionShape later = mcp_clock;
    later.sequence = 9;
    EXPECT_TRUE(sta::sdc::overrides(later, mcp_clock));
    EXPECT_FALSE(sta::sdc::overrides(mcp_clock, later));
}

TEST(SdcExceptions, PointsAndShapes)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("set_false_path -from [get_clocks clk] -rise_through u_out/A -through [get_nets m1] -fall_through u_mid1/u_leaf/u_ff/D "
                      "-to [get_ports q1] -comment async"));
    auto all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all[0].kind, Kind::FALSE_PATH);
    EXPECT_EQ(all[0].comment, "async");
    const auto p = points(f, 0);
    ASSERT_EQ(p.size(), 5u);
    EXPECT_EQ(p[0].role, Role::FROM);
    EXPECT_EQ(p[0].clocks, std::vector<std::string>{"clk"});
    // Throughs keep their order and transitions, whatever the flag.
    EXPECT_EQ(p[1].role, Role::THROUGH);
    EXPECT_EQ(p[1].through_index, 0);
    EXPECT_EQ(p[1].rf, RF::RISE);
    EXPECT_EQ(p[1].pins.size(), 1u);
    EXPECT_EQ(p[2].through_index, 1);
    EXPECT_EQ(p[2].nets.size(), 1u);
    EXPECT_EQ(p[3].through_index, 2);
    EXPECT_EQ(p[3].rf, RF::FALL);
    EXPECT_EQ(p[4].role, Role::TO);
    EXPECT_EQ(p[4].ports.size(), 1u);
    {
        le::ext::ReadView view = f.session.read();
        const auto s = sta::sdc::shape(view.root(), view.root().get_sta_mode_exceptions(f.mode)[0]);
        EXPECT_EQ(sta::sdc::specificity(s), 8 + 4 + 2);
    }

    ASSERT_TRUE(f.run("set_multicycle_path 2 -setup -end -from [get_cells u_mid1/u_leaf/u_ff] -to u_out/A"));
    all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all[1].multiplier, 2);
    EXPECT_EQ(all[1].setup_hold, le::StaSetupHold::SETUP);
    EXPECT_TRUE(all[1].end);
    EXPECT_EQ(points(f, 1)[0].cells.size(), 1u);
    // The same exception again replaces it; a -hold one is another.
    ASSERT_TRUE(f.run("set_multicycle_path 3 -setup -end -from [get_cells u_mid1/u_leaf/u_ff] -to u_out/A"));
    ASSERT_TRUE(f.run("set_multicycle_path 1 -hold -from [get_cells u_mid1/u_leaf/u_ff] -to u_out/A"));
    all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[1].multiplier, 3);
    EXPECT_EQ(all[2].setup_hold, le::StaSetupHold::HOLD);

    ASSERT_TRUE(f.run("set_max_delay 2.5 -ignore_clock_latency -from d -to q2"));
    ASSERT_TRUE(f.run("set_min_delay 0.5 -from d -to q2"));
    all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 5u);
    EXPECT_DOUBLE_EQ(all[3].value, 2.5e-9);
    EXPECT_EQ(all[3].setup_hold, le::StaSetupHold::SETUP);
    EXPECT_TRUE(all[3].ignore_clock_latency);
    EXPECT_EQ(all[4].setup_hold, le::StaSetupHold::HOLD);

    ASSERT_TRUE(f.run("set_max_delay 1 -probe -to q1"));
    EXPECT_EQ(f.logged("STA-SDC-045"), 1u);
    ASSERT_TRUE(f.run("set_max_delay 1 -to q1", "2.1"));
    EXPECT_EQ(f.error("set_max_delay -probe 1 -to q1"), "");  // 2.2 by default

    EXPECT_EQ(f.error("set_false_path"), "STA-SDC-050");
    EXPECT_EQ(f.error("set_false_path -from d -rise_from clk"), "STA-SDC-007");
    EXPECT_EQ(f.error("set_false_path -through nope"), "STA-SDC-025");
    EXPECT_EQ(f.error("set_multicycle_path 2 -start -end -to q1"), "STA-SDC-007");
    EXPECT_EQ(f.error("set_multicycle_path 1.5 -to q1"), "STA-SDC-005");
}

TEST(SdcExceptions, GroupPath)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("group_path -name inputs -from [all_inputs]"));
    auto groups = STA_ALL(f, path_group, path_groups);
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_EQ(groups[0].name, "inputs");
    EXPECT_DOUBLE_EQ(groups[0].weight, 1.0);  // defaults
    EXPECT_DOUBLE_EQ(groups[0].critical_range, 0.0);
    ASSERT_TRUE(f.run("group_path -name inputs -weight 3 -critical_range 0.2 -to q1"));
    groups = STA_ALL(f, path_group, path_groups);
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_DOUBLE_EQ(groups[0].weight, 3.0);
    EXPECT_DOUBLE_EQ(groups[0].critical_range, 0.2e-9);
    auto all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all[0].group, "inputs");
    // The same points in another group move there; -default sends them back.
    ASSERT_TRUE(f.run("group_path -name outs -to q1"));
    ASSERT_TRUE(f.run("group_path -default -from [all_inputs]"));
    all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all[0].group, "outs");
    EXPECT_TRUE(all[1].default_group);
    EXPECT_EQ(f.error("group_path -to q1"), "STA-SDC-051");
    EXPECT_EQ(f.error("group_path -name a -default -to q1"), "STA-SDC-051");
    EXPECT_EQ(f.error("group_path -name auto_default -to q1"), "STA-SDC-051");
    EXPECT_EQ(f.error("group_path -name a"), "STA-SDC-050");
    EXPECT_EQ(f.error("group_path -name a -weight -1 -to q1"), "STA-SDC-038");
}

TEST(SdcExceptions, ResetPath)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("set_false_path -from d -to q1"));
    ASSERT_TRUE(f.run("set_false_path -from d -to q2"));
    ASSERT_TRUE(f.run("set_multicycle_path 2 -from d -to q2"));
    ASSERT_TRUE(f.run("group_path -name g -from d"));
    // -setup narrows a both-checks exception to hold.
    auto removed = f.run("reset_path -setup -from d -to q2");
    ASSERT_TRUE(removed);
    EXPECT_EQ(*removed, "2");
    auto all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 4u);
    EXPECT_EQ(all[1].setup_hold, le::StaSetupHold::HOLD);
    // Only -from given: every exception from d, but never a group path.
    ASSERT_TRUE(f.run("reset_path -from d"));
    all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all[0].kind, Kind::GROUP_PATH);
    // -reset_path resets the paths' earlier exceptions for its check: a max
    // delay is a setup check, so the false path keeps hold.
    ASSERT_TRUE(f.run("set_false_path -from d -to q1"));
    ASSERT_TRUE(f.run("set_max_delay 3 -reset_path -from d -to q1"));
    all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[1].kind, Kind::FALSE_PATH);
    EXPECT_EQ(all[1].setup_hold, le::StaSetupHold::HOLD);
    EXPECT_EQ(all[2].kind, Kind::MAX_DELAY);
    EXPECT_TRUE(all[2].reset_path);
    ASSERT_TRUE(f.run("set_false_path -reset_path -from d -to q1"));
    all = STA_ALL(f, exception, exceptions);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all[1].kind, Kind::FALSE_PATH);
    EXPECT_EQ(all[1].setup_hold, le::StaSetupHold::BOTH);
}

TEST(SdcExceptions, DeleteAndUndoKeepPoints)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("set_false_path -from d -through u_out/A -to q1"));
    {
        le::ext::WriteView view = f.session.write("delete");
        const auto id = view.root().get_sta_mode_exceptions(f.mode)[0];
        ASSERT_TRUE(view.delete_sta_exception(id));
    }
    EXPECT_TRUE(STA_ALL(f, exception, exceptions).empty());
    ASSERT_TRUE(f.session.write().undo());
    ASSERT_EQ(STA_ALL(f, exception, exceptions).size(), 1u);
    EXPECT_EQ(points(f, 0).size(), 3u);
}
