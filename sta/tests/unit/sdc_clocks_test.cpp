// SDC clock commands (STA-032, plan §5.4.5): options to fields, derived
// generated clocks, inconsistent options from the command and from
// update_sta_clock, replacement of effective constraints, get_clocks.

#include "model/constraints.hpp"
#include "sdc_fixture.hpp"

#include <gtest/gtest.h>

namespace
{
    struct Fixture : sta::test::SdcFixture
    {
        std::vector<le::StaClockData> clocks()
        {
            le::ext::ReadView view = session.read();
            std::vector<le::StaClockData> out;
            for (le::StaClockId id : view.root().get_sta_mode_clocks(mode))
                out.push_back(*view.root().get_sta_clock(id));
            return out;
        }

        le::StaClockData clock(std::string_view name)
        {
            for (const auto &c : clocks())
                if (c.name == name)
                    return c;
            ADD_FAILURE() << "no clock " << name;
            return {};
        }

        template <typename Get>
        auto all(Get get)
        {
            le::ext::ReadView view = session.read();
            return get(view.root());
        }

        std::uint64_t count(std::string_view id) const
        {
            for (const auto &entry : log.counts())
                if (entry.id == id)
                    return entry.count;
            return 0;
        }
    };

    constexpr double ns = 1e-9;
}

TEST(SdcClocks, CreateClock)
{
    Fixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 -waveform {1 6} -comment main [get_ports clk]"));
    const auto clk = f.clock("clk");  // named after its source
    EXPECT_DOUBLE_EQ(clk.period, 10 * ns);
    ASSERT_EQ(clk.waveform.size(), 2u);
    EXPECT_DOUBLE_EQ(clk.waveform[1], 6 * ns);
    EXPECT_EQ(clk.source_ports.size(), 1u);
    EXPECT_EQ(clk.source_objects, std::vector<std::string>{"clk"});
    EXPECT_EQ(clk.comment, "main");
    EXPECT_EQ(clk.source, "t.sdc:1");
    EXPECT_GT(clk.sequence, 0);
    // A virtual clock needs a name; its waveform defaults to half the period.
    EXPECT_EQ(f.error("create_clock -period 4"), "STA-SDC-033");
    ASSERT_TRUE(f.run("create_clock -name vclk -period 4"));
    EXPECT_EQ(f.clock("vclk").waveform, (std::vector<double>{0, 2 * ns}));
    EXPECT_DOUBLE_EQ(f.clock("vclk").period, 4 * ns);
    EXPECT_TRUE(f.clock("vclk").source_objects.empty());
    // Inconsistent waveforms and periods.
    EXPECT_EQ(f.error("create_clock -name a -period 0"), "STA-SDC-030");
    EXPECT_EQ(f.error("create_clock -name a -period 10 -waveform {0 5 7}"), "STA-SDC-030");
    EXPECT_EQ(f.error("create_clock -name a -period 10 -waveform {5 2}"), "STA-SDC-030");
    EXPECT_EQ(f.error("create_clock -name a -period 10 -waveform {0 10}"), "STA-SDC-030");
    EXPECT_EQ(f.error("create_clock -name a -period 10 -waveform {0 x}"), "STA-SDC-005");
    EXPECT_EQ(f.error("create_clock -name a -waveform {0 5}"), "STA-SDC-006");
    EXPECT_EQ(f.clocks().size(), 2u);
    // In the mode's units.
    ASSERT_TRUE(f.run("set_units -time ps"));
    ASSERT_TRUE(f.run("create_clock -name fast -period 500"));
    EXPECT_DOUBLE_EQ(f.clock("fast").period, 500e-12);
}

TEST(SdcClocks, RedefineAndAdd)
{
    Fixture f;
    ASSERT_TRUE(f.run("create_clock -name c1 -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_clock -name c1 -period 8 [get_ports clk]"));  // same name: redefined
    ASSERT_EQ(f.clocks().size(), 1u);
    EXPECT_DOUBLE_EQ(f.clock("c1").period, 8 * ns);
    ASSERT_TRUE(f.run("create_clock -name c2 -period 5 -add [get_ports clk]"));  // -add keeps c1
    EXPECT_EQ(f.clocks().size(), 2u);
    ASSERT_TRUE(f.run("create_clock -name c3 -period 4 [get_ports clk]"));  // replaces both on clk
    ASSERT_EQ(f.clocks().size(), 1u);
    EXPECT_EQ(f.clocks()[0].name, "c3");
    EXPECT_EQ(f.count("STA-SDC-034"), 3u);
}

TEST(SdcClocks, GeneratedClocks)
{
    Fixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 -waveform {0 4} [get_ports clk]"));
    // Divided from the clock on its master pin.
    ASSERT_TRUE(f.run("create_generated_clock -name div2 -source [get_ports clk] -divide_by 2 [get_pins u_mid1/u_leaf/u_ff/Q]"));
    auto div2 = f.clock("div2");
    EXPECT_TRUE(div2.generated);
    EXPECT_EQ(div2.divide_by, 2);
    EXPECT_EQ(div2.master_object, "clk");
    EXPECT_TRUE(div2.master_port.valid());
    EXPECT_DOUBLE_EQ(div2.period, 20 * ns);
    EXPECT_EQ(div2.waveform, (std::vector<double>{0, 10 * ns}));
    // Multiplied, with a duty cycle; inverted.
    ASSERT_TRUE(f.run("create_generated_clock -name mul -source clk -multiply_by 2 -duty_cycle 25 -invert u_out/Z"));
    auto mul = f.clock("mul");
    EXPECT_DOUBLE_EQ(mul.period, 5 * ns);
    ASSERT_EQ(mul.waveform.size(), 2u);
    EXPECT_NEAR(mul.waveform[0], 1.25 * ns, 1e-18);
    EXPECT_NEAR(mul.waveform[1], 5 * ns, 1e-18);
    // Edges and shifts: edges 1, 3, 5 of the master (0, 10, 20) shifted.
    ASSERT_TRUE(f.run("create_generated_clock -name e -source clk -edges {1 3 5} -edge_shift {0 1 0} -master_clock clk u_mid2/u_buf/Z"));
    auto e = f.clock("e");
    EXPECT_EQ(e.edges, (std::vector<int>{1, 3, 5}));
    EXPECT_DOUBLE_EQ(e.period, 20 * ns);
    EXPECT_EQ(e.waveform, (std::vector<double>{0, 11 * ns}));
    EXPECT_EQ(e.master_clock, "clk");
    // -preinvert (SDC 2.2) inverts the master first; in a 2.1 file it warns.
    ASSERT_TRUE(f.run("create_generated_clock -name pre -source clk -divide_by 1 -preinvert u_mid1/u_buf/Z", "2.1"));
    EXPECT_EQ(f.clock("pre").waveform, (std::vector<double>{4 * ns, 10 * ns}));
    EXPECT_EQ(f.count("STA-SDC-010"), 1u);
    // Inconsistent options.
    EXPECT_EQ(f.error("create_generated_clock -source clk -divide_by 2 -edges {1 2 3} u_out/Z"), "STA-SDC-007");
    EXPECT_EQ(f.error("create_generated_clock -source clk u_out/Z"), "STA-SDC-031");
    EXPECT_EQ(f.error("create_generated_clock -source clk -divide_by 2 -duty_cycle 30 u_out/Z"), "STA-SDC-031");
    EXPECT_EQ(f.error("create_generated_clock -source clk -edges {1 2} u_out/Z"), "STA-SDC-031");
    EXPECT_EQ(f.error("create_generated_clock -source clk -edges {1 3 5} -edge_shift {0 1} u_out/Z"), "STA-SDC-031");
    EXPECT_EQ(f.error("create_generated_clock -source clk -multiply_by 2 -duty_cycle 100 u_out/Z"), "STA-SDC-031");
    EXPECT_EQ(f.error("create_generated_clock -divide_by 2 u_out/Z"), "STA-SDC-006");
    EXPECT_EQ(f.error("create_generated_clock -source clk -divide_by 2 {}"), "STA-SDC-033"); // as from a get_pins that found nothing
    EXPECT_EQ(f.error("create_generated_clock -source {clk d} -divide_by 2 u_out/Z"), "STA-SDC-032");
    EXPECT_EQ(f.error("create_generated_clock -source clk -divide_by 2 -master_clock nope u_out/Z"), "STA-SDC-025");
}

// A clock is a path group, so it can't have the name of one of STA's own; the
// clock it would have replaced stays.
TEST(SdcClocks, AutoGroupNames)
{
    Fixture f;
    ASSERT_TRUE(f.run("create_clock -name c -period 10 [get_ports clk]"));
    for (const char *name : {"auto_async", "auto_clock_gating", "auto_default"})
    {
        EXPECT_EQ(f.error(std::string("create_clock -period 5 [get_ports clk] -name ") + name), "STA-SDC-059");
        EXPECT_EQ(f.error(std::string("create_generated_clock -source clk -divide_by 2 u_out/Z -name ") + name), "STA-SDC-059");
        const auto clocks = STA_ALL(f, clock, clocks);
        ASSERT_EQ(clocks.size(), 1u) << name;
        EXPECT_EQ(clocks[0].name, "c");
    }
    EXPECT_TRUE(f.run("create_clock -name auto_clk -period 5 [get_ports clk]"));
}

TEST(SdcClocks, UpdateChecks)
{
    Fixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_generated_clock -name g -source clk -divide_by 2 u_out/Z"));
    le::ext::WriteView view = f.session.write("update");
    const auto ids = view.root().get_sta_mode_clocks(f.mode);
    const std::vector<le::StaClockId> clocks(ids.begin(), ids.end());
    le::StaClockChanges period;
    period.period = -1.0;
    EXPECT_FALSE(view.update_sta_clock(clocks[0], period));
    le::StaClockChanges waveform;
    waveform.waveform = std::vector<double>{3e-9};
    EXPECT_FALSE(view.update_sta_clock(clocks[0], waveform));
    le::StaClockChanges both;
    both.multiply_by = 3;  // and divide_by 2
    auto refused = view.update_sta_clock(clocks[1], both);
    ASSERT_FALSE(refused);
    EXPECT_NE(refused.error().find("STA-SDC-031"), std::string::npos);
    le::StaClockChanges fine;
    fine.period = 12e-9;
    EXPECT_TRUE(view.update_sta_clock(clocks[0], fine));
}

TEST(SdcClocks, LatencyUncertaintyTransition)
{
    Fixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_clock -name v -period 10"));
    ASSERT_TRUE(f.run("set_clock_latency -source -late -rise 0.5 [get_clocks clk]"));
    ASSERT_TRUE(f.run("set_clock_latency -max 0.2 -clock clk [get_pins u_mid1/u_leaf/u_ff/CK]"));
    EXPECT_EQ(f.error("set_clock_latency -early 0.1 clk"), "STA-SDC-035");
    auto latencies = f.all([&](const le::Root &root) {
        std::vector<le::StaClockLatencyData> out;
        for (auto id : root.get_sta_mode_clock_latencies(f.mode))
            out.push_back(*root.get_sta_clock_latency(id));
        return out;
    });
    ASSERT_EQ(latencies.size(), 2u);
    EXPECT_EQ(latencies[0].clocks, std::vector<std::string>{"clk"});
    EXPECT_TRUE(latencies[0].source_latency);
    EXPECT_EQ(latencies[0].early_late, le::StaEarlyLate::LATE);
    EXPECT_EQ(latencies[0].rf, le::StaRiseFall::RISE);
    EXPECT_DOUBLE_EQ(latencies[0].value, 0.5 * ns);
    EXPECT_EQ(latencies[1].pins.size(), 1u);
    EXPECT_EQ(latencies[1].for_clocks, std::vector<std::string>{"clk"});
    EXPECT_EQ(latencies[1].min_max, le::StaMinMax::MAX);
    // The same latency again replaces the first: the database holds the effective value.
    ASSERT_TRUE(f.run("set_clock_latency -source -late -rise 0.7 clk"));
    latencies = f.all([&](const le::Root &root) {
        std::vector<le::StaClockLatencyData> out;
        for (auto id : root.get_sta_mode_clock_latencies(f.mode))
            out.push_back(*root.get_sta_clock_latency(id));
        return out;
    });
    ASSERT_EQ(latencies.size(), 2u);
    EXPECT_DOUBLE_EQ(latencies[1].value, 0.7 * ns);

    ASSERT_TRUE(f.run("set_clock_uncertainty -setup 0.1 clk"));
    ASSERT_TRUE(f.run("set_clock_uncertainty -rise_from clk -to v -hold 0.05"));
    EXPECT_EQ(f.error("set_clock_uncertainty -from clk 0.1"), "STA-SDC-036");
    EXPECT_EQ(f.error("set_clock_uncertainty 0.1"), "STA-SDC-036");
    EXPECT_EQ(f.error("set_clock_uncertainty -from clk -to v 0.1 clk"), "STA-SDC-036");
    EXPECT_EQ(f.error("set_clock_uncertainty -from clk -rise_from v -to v 0.1"), "STA-SDC-007");
    auto uncertainties = f.all([&](const le::Root &root) {
        std::vector<le::StaClockUncertaintyData> out;
        for (auto id : root.get_sta_mode_clock_uncertainties(f.mode))
            out.push_back(*root.get_sta_clock_uncertainty(id));
        return out;
    });
    ASSERT_EQ(uncertainties.size(), 2u);
    EXPECT_EQ(uncertainties[0].setup_hold, le::StaSetupHold::SETUP);
    EXPECT_EQ(uncertainties[1].from_clocks, std::vector<std::string>{"clk"});
    EXPECT_EQ(uncertainties[1].from_rf, le::StaRiseFall::RISE);
    EXPECT_EQ(uncertainties[1].to_clocks, std::vector<std::string>{"v"});
    EXPECT_EQ(uncertainties[1].to_rf, le::StaRiseFall::BOTH);
    EXPECT_EQ(uncertainties[1].setup_hold, le::StaSetupHold::HOLD);

    ASSERT_TRUE(f.run("set_clock_transition -min 0.03 [all_clocks]"));
    EXPECT_EQ(f.error("set_clock_transition -0.1 clk"), "STA-SDC-038");
    EXPECT_EQ(f.error("set_clock_transition 0.1 u_out"), "STA-SDC-025");  // not a clock
    ASSERT_TRUE(f.run("set_propagated_clock clk"));
    ASSERT_TRUE(f.run("set_propagated_clock clk"));  // once
    EXPECT_EQ(f.all([&](const le::Root &root) { return root.get_sta_mode_propagated_clocks(f.mode).size(); }), 1u);
}

TEST(SdcClocks, GroupsSenseIdealAndChecks)
{
    Fixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_clock -name v1 -period 3"));
    ASSERT_TRUE(f.run("create_clock -name v2 -period 7"));
    ASSERT_TRUE(f.run("set_clock_groups -name g -asynchronous -allow_paths -group clk -group {v1 v2}"));
    EXPECT_EQ(f.error("set_clock_groups -group clk"), "STA-SDC-037");
    EXPECT_EQ(f.error("set_clock_groups -logically_exclusive -allow_paths -group clk"), "STA-SDC-037");
    EXPECT_EQ(f.error("set_clock_groups -asynchronous -logically_exclusive -group clk"), "STA-SDC-007");
    auto groups = f.all([&](const le::Root &root) { return *root.get_sta_clock_groups(root.get_sta_mode_clock_groups(f.mode)[0]); });
    EXPECT_EQ(groups.name, "g");
    EXPECT_EQ(groups.kind, le::StaClockGroupsKind::ASYNCHRONOUS);
    EXPECT_EQ(groups.groups, (std::vector<std::string>{"clk", "v1 v2"}));
    EXPECT_TRUE(groups.allow_paths);

    ASSERT_TRUE(f.run("set_sense -negative -clocks clk [get_pins u_out/Z]"));
    ASSERT_TRUE(f.run("set_clock_sense -pulse rise_triggered_high_pulse u_mid1/u_buf/Z"));
    EXPECT_EQ(f.error("set_sense u_out/Z"), "STA-SDC-039");
    EXPECT_EQ(f.error("set_sense -pulse sideways u_out/Z"), "STA-SDC-039");
    EXPECT_EQ(f.error("set_sense -positive -negative u_out/Z"), "STA-SDC-007");
    auto senses = f.all([&](const le::Root &root) {
        std::vector<le::StaClockSenseData> out;
        for (auto id : root.get_sta_mode_clock_senses(f.mode))
            out.push_back(*root.get_sta_clock_sense(id));
        return out;
    });
    ASSERT_EQ(senses.size(), 2u);
    EXPECT_EQ(senses[0].sense, le::StaClockSenseKind::NEGATIVE);
    EXPECT_EQ(senses[0].clocks, std::vector<std::string>{"clk"});
    EXPECT_EQ(senses[1].sense, le::StaClockSenseKind::RISE_TRIGGERED_HIGH_PULSE);

    ASSERT_TRUE(f.run("set_ideal_network -no_propagate [get_nets m1]"));
    ASSERT_TRUE(f.run("set_ideal_latency -rise 0.2 [get_ports d]"));
    ASSERT_TRUE(f.run("set_ideal_transition 0.05 [get_ports d]"));
    EXPECT_EQ(f.all([&](const le::Root &root) { return root.get_sta_ideal_network(root.get_sta_mode_ideal_networks(f.mode)[0])->nets.size(); }),
              1u);

    // A gating check keeps a margin it isn't given.
    ASSERT_TRUE(f.run("set_clock_gating_check -setup 0.1"));
    ASSERT_TRUE(f.run("set_clock_gating_check -hold 0.02 -high"));
    auto gating = f.all([&](const le::Root &root) {
        std::vector<le::StaClockGatingCheckData> out;
        for (auto id : root.get_sta_mode_clock_gating_checks(f.mode))
            out.push_back(*root.get_sta_clock_gating_check(id));
        return out;
    });
    ASSERT_EQ(gating.size(), 1u);
    EXPECT_DOUBLE_EQ(gating[0].setup.value_or(0), 0.1 * ns);
    EXPECT_DOUBLE_EQ(gating[0].hold.value_or(0), 0.02 * ns);
    EXPECT_EQ(gating[0].active, "high");

    ASSERT_TRUE(f.run("set_min_pulse_width -high 1.5 clk"));
    ASSERT_TRUE(f.run("set_min_pulse_width 1.0"));
    EXPECT_EQ(f.error("set_min_pulse_width -high -low 1 clk"), "STA-SDC-007");
    ASSERT_TRUE(f.run("set_max_time_borrow 0.4 [get_cells -hier u_ff]"));
    EXPECT_EQ(f.all([&](const le::Root &root) { return root.get_sta_max_time_borrow(root.get_sta_mode_max_time_borrows(f.mode)[0])->cells.size(); }),
              2u);

    // set_clock_jitter (SDC 2.2): the two settings merge.
    ASSERT_TRUE(f.run("set_clock_jitter -clock clk -cycle 0.02"));
    ASSERT_TRUE(f.run("set_clock_jitter -clock clk -duty_cycle 0.01"));
    auto jitter = f.all([&](const le::Root &root) {
        std::vector<le::StaClockJitterData> out;
        for (auto id : root.get_sta_mode_clock_jitters(f.mode))
            out.push_back(*root.get_sta_clock_jitter(id));
        return out;
    });
    ASSERT_EQ(jitter.size(), 1u);
    EXPECT_DOUBLE_EQ(jitter[0].cycle.value_or(0), 0.02 * ns);
    EXPECT_DOUBLE_EQ(jitter[0].duty_cycle.value_or(0), 0.01 * ns);
    EXPECT_EQ(f.error("set_clock_jitter -clock clk"), "STA-SDC-038");
}

TEST(SdcClocks, GetClocks)
{
    Fixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_clock -name vclk -period 5"));
    using Names = std::vector<std::string>;
    EXPECT_EQ(f.names("get_clocks"), (Names{"clk", "vclk"}));
    EXPECT_EQ(f.names("get_clocks v*"), Names{"vclk"});
    EXPECT_EQ(f.names("all_clocks"), (Names{"clk", "vclk"}));
    EXPECT_EQ(*f.run("get_clocks nope"), "");
    EXPECT_EQ(f.count("STA-SDC-028"), 1u);
    // Clocks come first for an argument that takes them.
    le::ext::WriteView view = f.session.write("lookup");
    sta::sdc::SdcContext context(view, f.mode, f.netlist, &f.log);
    using K = sta::sdc::ObjectKind;
    auto found = sta::sdc::objects(context, {"clk"}, {K::clock, K::port});
    ASSERT_TRUE(found);
    EXPECT_EQ(found->front().kind, K::clock);
    const std::string token = sta::sdc::token(context, found->front());
    EXPECT_EQ(*sta::sdc::resolve(context, token), found->front()) << token;
}
