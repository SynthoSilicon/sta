// What sta_run stores (STA-069, plan §3.5.2, §5.8.10): the same paths as
// sta_paths, summaries, which snapshots are kept, when one is stale, and that
// storing is no change of the timing.

#include "check_fixture.hpp"

#include "report/paths.hpp"
#include "results/snapshot.hpp"
#include "sta/sta.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;
    using Args = std::vector<std::string>;

    struct Snapshots : Checks
    {
        using Checks::Checks;

        sta::Result<le::StaSnapshotId> try_update(const Args &args = {}) { return sta::results::run(ctx, *engine, args); }
        le::StaSnapshotId update(const Args &args = {})
        {
            const auto made = try_update(args);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            return made.value_or(le::StaSnapshotId{});
        }
        std::string refused(const Args &args)
        {
            const auto made = try_update(args);
            return made ? "" : made.error().id;
        }
        std::string report(const Args &args)
        {
            const le::ext::ReadView view = session.read();
            const auto text = sta::report::report_paths(*engine, view, args, "today");
            EXPECT_TRUE(text) << (text ? "" : text.error().text);
            return text.value_or("");
        }
        // Without what is above the first path.
        std::string body(const Args &args)
        {
            const std::string text = report(args);
            return text.substr(text.find("\n\n") + 2);
        }
        std::string tokens(le::StaSnapshotId id)
        {
            const le::ext::ReadView view = session.read();
            std::vector<std::string> out;
            for (const le::StaPathId path : view.root().get_sta_snapshot_paths(id))
                out.push_back(view.format_token(path));
            return sta::util::join_tcl_list(out);
        }
        le::StaSnapshotData data(le::StaSnapshotId id) { return *session.read().root().get_sta_snapshot(id); }
        std::vector<le::StaPathData> paths(le::StaSnapshotId id)
        {
            const le::ext::ReadView view = session.read();
            std::vector<le::StaPathData> out;
            for (const le::StaPathId path : view.root().get_sta_snapshot_paths(id))
                out.push_back(*view.root().get_sta_path(path));
            return out;
        }
        std::vector<std::string> names()
        {
            const le::ext::ReadView view = session.read();
            std::vector<std::string> out;
            view.root().for_each_sta_snapshot_id([&](le::StaSnapshotId id) { out.push_back(view.root().get_sta_snapshot(id)->name); });
            std::ranges::sort(out);
            return out;
        }
        bool stale(le::StaSnapshotId id)
        {
            const le::ext::ReadView view = session.read();
            return sta::results::stale(*engine, view, *view.root().get_sta_snapshot(id));
        }
        // How many objects of each result class there are.
        std::array<std::size_t, 4> objects()
        {
            const le::ext::ReadView view = session.read();
            std::array<std::size_t, 4> n{};
            view.root().for_each_sta_snapshot_id([&](auto) { ++n[0]; });
            view.root().for_each_sta_summary_id([&](auto) { ++n[1]; });
            view.root().for_each_sta_path_id([&](auto) { ++n[2]; });
            view.root().for_each_sta_path_step_id([&](auto) { ++n[3]; });
            return n;
        }
    };

    void constrain(Snapshots &f)
    {
        f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_clock_uncertainty 0.02 [get_clocks clk]", "set_propagated_clock clk",
               "set_clock_latency -source -early 0.03 clk", "set_clock_latency -source -late 0.05 clk",
               "set_input_delay 0.2 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]", "set_output_delay 0.3 -clock clk [get_ports out]",
               "set_input_transition 0.05 [all_inputs]", "set_load 0.01 [all_outputs]", "set_drive 0.5 [get_ports a]"});
    }

    void wire(Snapshots &f, const std::string &net, const std::string &from, const std::string &to)
    {
        const auto corner = f.session.write("corner").create_rc_corner({.name = "typ"});
        ASSERT_TRUE(corner) << corner.error();
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        for (const std::string &pin : {from, to})
        {
            const std::uint32_t node = rc.add_node();
            rc.add_pin(node, f.netlist->pin_occurrence(f.netlist->find_pin(pin)));
            rc.add_capacitor(node, 2e-15);
            if (node > 0)
                rc.add_resistor(node - 1, node, 1000);
        }
        ASSERT_TRUE(rc.create(view, *corner, f.netlist->net_occurrence(f.netlist->find_net(net)), "mock"));
    }

    // The delay of g2, more of the net after it, and r3's setup and hold time.
    void override_some(Snapshots &f)
    {
        const auto at = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
        le::ext::WriteView view = f.session.write("override");
        ASSERT_TRUE(view.create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::CELL, .from = at("g2/A1"), .to = at("g2/Z"), .value = 0.1 * ns}));
        ASSERT_TRUE(view.create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::NET, .from = at("g2/Z"), .to = at("r3/D"), .add = true, .value = 0.02 * ns}));
        for (const le::StaLibraryCheck check : {le::StaLibraryCheck::SETUP, le::StaLibraryCheck::HOLD})
            ASSERT_TRUE(view.create_sta_check_override({.scenario = f.scenario, .check = check, .from = at("r3/CK"), .to = at("r3/D"), .value = 0.03 * ns}));
    }

    const char *const gates = R"(
module gates (clk, d, e, y, z);
  input clk, d, e;
  output y, z;
  wire k, a, b, m, g;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  DFF_X1 r2 (.D(d), .CK(k), .Q(b));
  INV_X1 i (.A(b), .Z(m));
  BUF_X1 u (.A(a), .Z(y));
  BUF_X1 v (.A(m), .Z(z));
  NAND2_X1 n (.A(k), .B(a), .Z(g));
  DFF_X1 r3 (.D(e), .CK(g));
endmodule
)";
    const char *const as_data = R"(
module asdata (clk, c2, d, q);
  input clk, c2, d;
  output q;
  wire n;
  XOR2_X1 x (.A(d), .B(clk), .Z(n));
  DFF_X1 r (.D(n), .CK(c2), .Q(q));
endmodule
)";
}

// Everything a report shows of a path is stored with it.
TEST(Snapshot, PrintsLikeTheTimingItIsOf)
{
    struct Case
    {
        const char *design, *text;
        std::function<void(Snapshots &)> constrain;
        // What the report has to have, for the case to test what it is for.
        std::vector<const char *> shows;
    };
    const auto clocks = [](Snapshots &f)
    {
        f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.5 -waveform {0 0.6} [get_ports clk_b]",
               "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]", "set_clock_latency -source 0.04 clk_a",
               "set_input_delay 0.1 -clock clk_a [concat [get_ports d] [get_ports sel]]", "set_output_delay 0.2 -clock clk_b [get_ports out]",
               "set_drive 1 [get_ports clk_a]"});
    };
    const Case cases[] = {
        {"reg2reg", "", [](Snapshots &f) { constrain(f); }, {"recovery", "removal", "input delay", "output delay", "shared", "credit for", "uncertainty"}},
        {"reg2reg", "",
         [](Snapshots &f)
         {
             constrain(f);
             wire(f, "n2", "g2/Z", "r3/D");
             f.sdc({"set_timing_derate -late 1.07", "set_timing_derate -early 0.93", "set_timing_derate -late -cell_check 1.21"});
         },
         {", RC", ", derate 1.21"}},
        {"reg2reg", "",
         [](Snapshots &f)
         {
             f.sdc({"set_max_delay 1 -to [get_ports out]", "set_max_delay 0.8 -to [get_pins r1/D]", "set_min_delay 0.1 -to [get_pins r1/D]", "set_output_delay 0.1 [get_ports out]"});
         },
         {"Clocks:   none to none", "maximum delay", "minimum delay"}},
        {"reg2reg", "", [](Snapshots &f) { constrain(f); override_some(f); }, {"rise, override", ", override", "setup time of end, override", "hold time of end, override"}},
        {"multiclock", "", [&](Snapshots &f) { clocks(f); f.sdc({"set_propagated_clock [all_clocks]"}); }, {"clk_a rise at ", "one period of", "port drive"}},
        {"multiclock", "", [&](Snapshots &f) { clocks(f); f.sdc({"set_clock_latency 0.3 [all_clocks]", "set_multicycle_path 2 -from [get_clocks div2]"}); }, {"ideal latency"}},
        {"multiclock", "", [&](Snapshots &f) { clocks(f); f.sdc({"set_max_delay 0.6 -ignore_clock_latency -from [get_cells ra]"}); }, {"maximum delay"}},
        {"latchy", "",
         [](Snapshots &f) { f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_propagated_clock clk"}); },
         {"Borrows:", "time borrowed before the start"}},
        {"latchy", "",
         [](Snapshots &f)
         {
             f.sdc({"create_clock -name clk -period 0.5 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_max_time_borrow 0.01 [get_clocks clk]"});
         },
         {"borrowing limit of"}},
        {"gates", gates,
         [](Snapshots &f)
         {
             f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_data_check -from [get_pins v/A] -to [get_pins u/A] -setup 0.04",
                    "set_data_check -from [get_pins v/A] -to [get_pins u/A] -hold 0.03"});
         },
         {"clock gating setup", "clock gating hold", "data setup against v/A", "data hold against v/A"}},
        {"asdata", as_data,
         [](Snapshots &f)
         {
             f.sdc({"create_clock -name clk -period 1 -waveform {0.2 0.6} [get_ports clk]", "create_clock -name c2 -period 1 [get_ports c2]",
                    "set_clock_latency -source 0.07 clk", "set_drive 1 [get_ports clk]", "set_propagated_clock clk"});
         },
         {"Start:    clk"}},
        {"reg2reg", "", [](Snapshots &f) { constrain(f); f.vary_all(); }, {"3 standard deviations of ", ", without the shared clock path's"}},
        {"latchy", "",
         [](Snapshots &f)
         {
             f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_propagated_clock clk"});
             f.vary_all();
         },
         {"Borrows:", "standard deviations of "}},
    };
    for (std::size_t i = 0; i < std::size(cases); ++i)
    {
        const Case &c = cases[i];
        SCOPED_TRACE(std::format("{} {}", c.design, i));
        Snapshots f(c.design, c.text);
        c.constrain(f);
        const Args which{"-check", "both", "-count", "40", "-per_endpoint", "4"};
        const std::string stored = f.tokens(f.update(which));
        std::string all;
        for (const Args &with : std::vector<Args>{{}, {"-with_clocks"}, {"-with_clocks", "-split_nets"}, {"-with_master_clocks", "-columns", "slew load derate crosstalk sigma"}})
        {
            Args live = which, old{"-stored", stored};
            for (Args *args : {&live, &old})
            {
                args->insert(args->end(), {"-digits", "9"});
                args->insert(args->end(), with.begin(), with.end());
            }
            live.insert(live.end(), {"-split_by", "group"});
            const std::string text = f.body(live);
            EXPECT_EQ(f.body(old), text);
            all += text;
        }
        for (const char *what : c.shows)
            EXPECT_TRUE(all.contains(what)) << what;
    }
}

// A stored path's deviations make up its slack.
TEST(Snapshot, HoldsDeviations)
{
    Snapshots f("reg2reg");
    constrain(f);
    f.vary_all();
    f.option("statistical_sigmas", "2.5");
    const le::StaSnapshotId id = f.update({"-check", "both", "-count", "20"});
    const le::ext::ReadView view = f.session.read();
    std::size_t shared = 0, varied = 0;
    for (const le::StaPathId path : view.root().get_sta_snapshot_paths(id))
    {
        const le::StaPathData &p = *view.root().get_sta_path(path);
        const auto square = [](double x) { return x * x; };
        EXPECT_EQ(p.sigmas, 2.5);
        expect_near(square(p.slack_sigma), square(p.arrival_sigma) + square(p.end_clock_sigma) + square(p.check_sigma) - square(p.shared_clock_sigma));
        const double mean = p.check == le::StaPathCheck::SETUP ? p.required - p.arrival : p.arrival - p.required;
        EXPECT_NEAR(p.slack, mean - 2.5 * p.slack_sigma, 1e-18);
        const le::StaPathStepData &last = *view.root().get_sta_path_step(view.root().get_sta_path_steps(path).back());
        expect_near(last.arrival_sigma, p.arrival_sigma);
        for (const le::StaPathStepId step : view.root().get_sta_path_steps(path))
            varied += view.root().get_sta_path_step(step)->delay_sigma > 0;
        shared += p.shared_clock_sigma > 0;
    }
    EXPECT_GT(shared, 0u);
    EXPECT_GT(varied, 0u);
}

TEST(Snapshot, HoldsWhatWasAsked)
{
    Snapshots f("reg2reg");
    constrain(f);
    const le::StaSnapshotId id = f.update({"-check", "both", "-count", "3", "-per_endpoint", "2", "-in_group", "clk", "-slack_below", "10", "-distinct_routes"});
    const le::StaSnapshotData d = f.data(id);
    EXPECT_EQ(d.name, "update_1");
    EXPECT_EQ(d.command, "sta_run -check both -count 3 -per_endpoint 2 -in_group clk -slack_below 10 -distinct_routes");
    EXPECT_EQ(d.design, std::optional(f.netlist->top()));
    EXPECT_EQ(d.scenarios, std::vector{f.scenario});
    EXPECT_EQ(d.check, le::StaPathCheck::BOTH);
    EXPECT_EQ(d.count, 3);
    EXPECT_EQ(d.per_endpoint, 2);
    EXPECT_EQ(d.groups, std::vector<std::string>{"clk"});
    expect_near(d.slack_below.value_or(0), 10 * ns);
    EXPECT_TRUE(d.distinct_routes);
    EXPECT_FALSE(d.keep);

    // Summaries: every group with endpoints, whatever the paths asked for.
    const Slacks &s = f.slacks();
    const le::ext::ReadView view = f.session.read();
    const le::Root &root = view.root();
    std::size_t groups = 0;
    for (int mm : {early, late})
        for (int g = 0; g < s.group_count(); ++g)
            groups += s.summary(mm, g).endpoints > 0;
    EXPECT_EQ(root.get_sta_snapshot_summaries(id).size(), groups);
    EXPECT_GT(groups, 2u);
    for (const le::StaSummaryId each : root.get_sta_snapshot_summaries(id))
    {
        const le::StaSummaryData &x = *root.get_sta_summary(each);
        int group = 0;
        while (s.group_name(group) != x.group)
            ++group;
        const SlackSummary expected = s.summary(x.check == le::StaPathCheck::SETUP ? late : early, group);
        EXPECT_EQ(x.scenario, std::optional(f.scenario));
        EXPECT_EQ(x.worst_slack, expected.worst);
        EXPECT_EQ(x.total_negative_slack, expected.total_negative);
        EXPECT_EQ(x.endpoints, static_cast<int>(expected.endpoints));
        EXPECT_EQ(x.failing_endpoints, static_cast<int>(expected.violations));
    }

    // Paths: setup first, worst first, at most what was asked for.
    const auto &paths = root.get_sta_snapshot_paths(id);
    ASSERT_EQ(paths.size(), 6u);
    for (std::size_t i = 0; i < paths.size(); ++i)
    {
        const le::StaPathData &p = *root.get_sta_path(paths[i]);
        EXPECT_EQ(p.check, i < 3 ? le::StaPathCheck::SETUP : le::StaPathCheck::HOLD);
        if (i % 3)
            EXPECT_GE(p.slack, root.get_sta_path(paths[i - 1])->slack);
        EXPECT_EQ(p.scenario, f.scenario);
        EXPECT_EQ(p.group, "clk");
        const auto points = root.get_sta_path_steps(paths[i]);
        ASSERT_FALSE(points.empty());
        const le::StaPathStepData &first = *root.get_sta_path_step(points.front()), &last = *root.get_sta_path_step(points.back());
        EXPECT_EQ(first.name, p.start);
        EXPECT_EQ(first.pin, p.start_pin);
        EXPECT_EQ(first.port, p.start_port);
        EXPECT_NE(first.pin.id.valid(), first.port.valid());
        EXPECT_EQ(last.name, p.end);
        EXPECT_EQ(last.pin, p.end_pin);
        EXPECT_EQ(last.port, p.end_port);
        EXPECT_EQ(last.arrival, p.arrival);
        for (std::size_t k = 0; k < points.size(); ++k)
        {
            const le::StaPathStepData &x = *root.get_sta_path_step(points[k]);
            const auto pin = f.netlist->find_pin(x.name);
            ASSERT_NE(pin, sta::netlist::none) << x.name;
            if (x.pin.id.valid())
                EXPECT_EQ(f.netlist->pin(x.pin), pin);
            else
                EXPECT_EQ(f.netlist->port(x.port), pin);
            ASSERT_TRUE(x.net.id.valid());
            EXPECT_EQ(f.netlist->net(x.net), f.netlist->pins()[pin].net);
            EXPECT_EQ(x.net_name, f.netlist->nets()[f.netlist->pins()[pin].net].name);
            if (k)
                expect_near(root.get_sta_path_step(points[k - 1])->arrival + x.delay, x.arrival);
        }
    }
}

TEST(Snapshot, DefaultsAreTheOptions)
{
    Snapshots f("reg2reg");
    constrain(f);
    le::StaSnapshotData d = f.data(f.update());
    EXPECT_EQ(d.check, le::StaPathCheck::BOTH);
    EXPECT_EQ(d.count, 10);
    EXPECT_EQ(d.per_endpoint, 1);
    f.option("path_max_paths", "2");
    f.option("path_nworst", "5");
    f.option("path_delay_type", "min");
    const le::StaSnapshotId id = f.update();
    d = f.data(id);
    EXPECT_EQ(d.check, le::StaPathCheck::HOLD);
    EXPECT_EQ(d.count, 5); // room for one endpoint's
    EXPECT_EQ(d.per_endpoint, 5);
    for (const le::StaPathData &p : f.paths(id))
        EXPECT_EQ(p.check, le::StaPathCheck::HOLD);
    f.option("path_delay_type", "max");
    EXPECT_EQ(f.data(f.update({"-count", "1"})).check, le::StaPathCheck::SETUP);

    const le::StaSnapshotId none = f.update({"-no_paths"});
    EXPECT_EQ(f.data(none).count, 0);
    EXPECT_TRUE(f.paths(none).empty());
    EXPECT_GT(f.objects()[1], 0u);

    EXPECT_EQ(f.refused({"-no_paths", "-count", "1"}), "STA-SDC-007");
    EXPECT_EQ(f.refused({"-count", "0"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-check", "late"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-in_group", "nope"}), "STA-RPT-004");
    EXPECT_EQ(f.refused({"-to", "nope"}), "STA-RPT-003");
    EXPECT_EQ(f.refused({"-pba", "path"}), "STA-SDC-002");
    // What was there stays when an update fails.
    EXPECT_EQ(f.names(), std::vector<std::string>{"update_4"});
}

TEST(Snapshot, OnlyTheNewestAreKept)
{
    Snapshots f("reg2reg");
    constrain(f);
    using Names = std::vector<std::string>;
    f.update();
    const auto one = f.objects();
    for (const std::size_t n : one)
        EXPECT_GT(n, 0u);
    f.update();
    EXPECT_EQ(f.names(), Names{"update_2"});
    EXPECT_EQ(f.objects(), one); // nothing of the first is left
    const le::StaSnapshotId kept = f.update({"-keep"});
    EXPECT_EQ(f.names(), (Names{"update_2", "update_3"}));
    f.update();
    EXPECT_EQ(f.names(), (Names{"update_3", "update_4"}));
    f.option("result_retention", "2");
    f.update();
    f.update();
    EXPECT_EQ(f.names(), (Names{"update_3", "update_5", "update_6"}));
    // Not kept any more, it is the oldest.
    ASSERT_TRUE(f.session.write("keep").update_sta_snapshot(kept, {.keep = false}));
    f.update();
    EXPECT_EQ(f.names(), (Names{"update_6", "update_7"}));
    f.option("result_retention", "0");
    EXPECT_FALSE(f.update().valid());
    EXPECT_TRUE(f.names().empty());
    EXPECT_EQ(f.objects(), (std::array<std::size_t, 4>{}));
    EXPECT_TRUE(f.update({"-keep"}).valid());
}

// Storing results is no change of what they come from.
TEST(Snapshot, StoringLeavesTimingUpToDate)
{
    Snapshots f("reg2reg");
    constrain(f);
    f.slacks();
    const auto before = f.timed;
    const auto timing_version = [&]
    {
        const le::ext::ReadView view = f.session.read();
        return f.engine->timing_version();
    };
    const std::uint64_t version = timing_version();
    f.update();
    const le::StaSnapshotId id = f.update({"-count", "3"});
    f.slacks();
    EXPECT_EQ(f.timed, before);
    EXPECT_EQ(timing_version(), version);
    EXPECT_FALSE(f.stale(id));
    ASSERT_TRUE(f.session.write("keep").update_sta_snapshot(id, {.keep = true}));
    EXPECT_FALSE(f.stale(id));
    ASSERT_TRUE(f.session.write("delete").delete_sta_snapshot(id));
    f.slacks();
    EXPECT_EQ(f.timed, before);
}

// Each thing the stored timing depends on, changed on its own.
TEST(Snapshot, IsStaleAfterAChange)
{
    struct Change
    {
        const char *what;
        std::function<void(Snapshots &)> make;
        bool stale = true;
    };
    const Change changes[] = {
        {"a constraint", [](Snapshots &f) { f.sdc({"set_input_delay 0.25 -clock clk [get_ports a]"}); }},
        {"a clock",
         [](Snapshots &f)
         {
             le::ext::WriteView view = f.session.write("period");
             ASSERT_TRUE(view.update_sta_clock(view.root().get_sta_mode_clocks(f.mode).front(), {.period = 0.9 * ns}));
         }},
        {"an option", [](Snapshots &f) { f.option("crpr_enabled", "0"); }},
        {"the scenario", [](Snapshots &f) { ASSERT_TRUE(f.session.write("hold").update_sta_scenario(f.scenario, {.hold = false})); }},
        {"the corner",
         [](Snapshots &f)
         {
             le::ext::WriteView view = f.session.write("corner");
             ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.temperature = 85}));
         }},
        {"an override", [](Snapshots &f) { override_some(f); }},
        {"a cell variation", [](Snapshots &f) { f.vary(0.05); }},
        {"parasitics", [](Snapshots &f) { wire(f, "n2", "g2/Z", "r3/D"); }},
        {"a library",
         [](Snapshots &f)
         {
             le::ext::WriteView view = f.session.write("library");
             le::LibertyPinId pin;
             view.root().for_each_liberty_pin_id([&](le::LibertyPinId id) { if (view.root().get_liberty_pin(id)->name == "A") pin = id; });
             ASSERT_TRUE(view.update_liberty_pin(pin, {.fall_capacitance = 12e-15}));
         }},
        {"the netlist",
         [](Snapshots &f)
         {
             le::ext::WriteView view = f.session.write("swap");
             const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)).id; };
             const auto net = view.root().get_pin(pin("g2/A1"))->net;
             ASSERT_TRUE(view.update_pin(pin("g1/A"), {.net = net}));
         }},
        {"undo", [](Snapshots &f) { f.undo(); }},
        {"a new engine", [](Snapshots &f) { sta::reset(f.ctx); f.engine = sta::engine(f.ctx); }},
        {"a SPICE setup", [](Snapshots &f) { ASSERT_TRUE(f.session.write("spice").create_sta_spice_setup({.name = "s", .cell_netlists = {"x.spice"}})); }, false},
        {"a technology", [](Snapshots &f) { ASSERT_TRUE(f.session.write("purpose").create_technology({.database_units_microns = 2000})); }, false},
    };
    for (const Change &c : changes)
    {
        SCOPED_TRACE(c.what);
        Snapshots f("reg2reg");
        constrain(f);
        const le::StaSnapshotId id = f.update({"-keep"});
        EXPECT_FALSE(f.stale(id));
        const std::string stored = f.tokens(id), before = f.body({"-stored", stored});
        c.make(f);
        EXPECT_EQ(f.stale(id), c.stale);
        // A report works timing out again, but doesn't store it.
        f.report({"-check", "both"});
        EXPECT_EQ(f.stale(id), c.stale);
        EXPECT_EQ(f.names(), std::vector<std::string>{"update_1"});
        EXPECT_EQ(f.body({"-stored", stored}), before);
        EXPECT_EQ(f.report({"-stored", stored}).contains("changed since"), c.stale);
        const le::StaSnapshotId next = f.update();
        EXPECT_FALSE(f.stale(next));
        EXPECT_EQ(f.stale(id), c.stale);
    }
}

// In a step that is still open, as a typed line's is, .stale is right too: after an
// update that follows an edit, and after an edit that follows the update.
TEST(Snapshot, IsStaleInAnOpenStep)
{
    Snapshots f("reg2reg");
    constrain(f);
    le::StaSnapshotId id;
    {
        const le::ext::Transaction line = f.ctx.transaction("line");
        f.sdc({"set_clock_uncertainty 0.1 [get_clocks clk]"});
        id = f.update({"-keep"});
        EXPECT_FALSE(f.stale(id));
    }
    EXPECT_FALSE(f.stale(id));
    {
        const le::ext::Transaction line = f.ctx.transaction("line");
        f.sdc({"set_clock_uncertainty 0.2 [get_clocks clk]"});
        EXPECT_TRUE(f.stale(id));
    }
    EXPECT_TRUE(f.stale(id));
}

// Another design to time is another timing, though nothing in the database changed.
TEST(Snapshot, IsStaleForAnotherDesign)
{
    Snapshots f("reg2reg");
    constrain(f);
    const le::StaSnapshotId id = f.update();
    le::DesignId other;
    {
        const le::ext::ReadView view = f.session.read();
        const auto &root = view.root();
        root.for_each_schematic_id([&](le::SchematicId s) { if (root.get_schematic(s)->design != f.netlist->top()) other = root.get_schematic(s)->design; });
        ASSERT_TRUE(other.valid());
    }
    const le::ext::ReadView view = f.session.read();
    le::StaSnapshotData d = *view.root().get_sta_snapshot(id);
    EXPECT_FALSE(sta::results::stale(*f.engine, view, d));
    d.design = other;
    EXPECT_TRUE(sta::results::stale(*f.engine, view, d));
}

TEST(Snapshot, UndoPassesItBy)
{
    Snapshots f("reg2reg");
    constrain(f);
    const double before = f.slack("r3/D", CheckKind::setup);
    f.sdc({"set_clock_uncertainty 0.1 [get_clocks clk]"});
    const le::StaSnapshotId id = f.update();
    const auto objects = f.objects();
    f.undo(); // the uncertainty, not the snapshot
    EXPECT_EQ(f.objects(), objects);
    EXPECT_TRUE(f.stale(id));
    expect_near(f.slack("r3/D", CheckKind::setup), before);
    ASSERT_TRUE(f.session.write().redo());
    EXPECT_EQ(f.objects(), objects);
}

// A stored path still reads as it was when what it names is gone.
TEST(Snapshot, OutlivesWhatItNames)
{
    Snapshots f("reg2reg");
    constrain(f);
    const le::StaSnapshotId id = f.update({"-to", "r3/D", "-check", "setup"});
    const std::string stored = f.tokens(id), before = f.body({"-stored", stored, "-with_clocks", "-split_nets"});
    const auto g2 = f.netlist->occurrence(f.netlist->find_instance("g2")).id;
    ASSERT_TRUE(f.session.write("delete").delete_instance(g2));
    STA_DELETE(f, clock, clocks, named("clk"));
    EXPECT_EQ(f.body({"-stored", stored, "-with_clocks", "-split_nets"}), before);
    ASSERT_TRUE(f.session.write("delete").delete_sta_scenario(f.scenario));
    std::string expected = before;
    for (std::size_t at = 0; (at = expected.find("Scenario: default", at)) != std::string::npos; ++at)
        expected.replace(at, 17, "Scenario: (deleted)");
    EXPECT_EQ(f.body({"-stored", stored, "-with_clocks", "-split_nets"}), expected);
    // Taken away with the snapshot, whatever else is gone.
    ASSERT_TRUE(f.session.write("delete").delete_sta_snapshot(id));
    EXPECT_EQ(f.objects(), (std::array<std::size_t, 4>{}));
}

TEST(Snapshot, StoredPathsAreChosenAlready)
{
    Snapshots f("reg2reg");
    constrain(f);
    const std::string stored = f.tokens(f.update());
    const auto refused = [&](const Args &args)
    {
        const le::ext::ReadView view = f.session.read();
        const auto text = sta::report::report_paths(*f.engine, view, args, "today");
        return text ? "" : text.error().id;
    };
    for (const Args &with : std::vector<Args>{{"-to", "r3/D"}, {"-count", "2"}, {"-check", "hold"}, {"-split_by", "group"}, {"-slack_above", "0"}, {"-scenarios", "default"}})
    {
        Args args{"-stored", stored};
        args.insert(args.end(), with.begin(), with.end());
        EXPECT_EQ(refused(args), "STA-SDC-007") << with.front();
    }
    EXPECT_EQ(refused({"-stored", "r3/D"}), "STA-RPT-003");
    EXPECT_EQ(refused({"-stored", "sta_scenario:default"}), "STA-RPT-003");
    EXPECT_TRUE(f.report({"-stored", ""}).ends_with("\n\nNo path found.\n"));
    EXPECT_TRUE(f.report({"-stor", stored, "-list"}).starts_with("sta_paths -stor {")) << f.report({"-stor", stored, "-list"});
    EXPECT_FALSE(f.report({"-stored", stored}).contains("sta_path:"));
}

// Each kind of check is stored, whatever the others' slacks are, and what isn't
// stored is said.
TEST(Snapshot, EveryKindOfPath)
{
    Snapshots f("gates", gates);
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_data_check -from [get_pins v/A] -to [get_pins u/A] -setup 0.04",
           "set_data_check -from [get_pins v/A] -to [get_pins u/A] -hold 0.03", "set_min_pulse_width 0.1", "set_input_delay 0.1 -clock clk [concat [get_ports d] [get_ports e]]"});
    using T = le::StaCheckKind;
    std::vector<T> types;
    const le::StaSnapshotId id = f.update({"-check", "both", "-count", "1"});
    for (const le::StaPathData &p : f.paths(id))
        types.push_back(p.check_kind);
    std::ranges::sort(types);
    std::vector<T> expected{T::SETUP, T::HOLD, T::CLOCK_GATING_SETUP, T::CLOCK_GATING_HOLD, T::DATA_SETUP, T::DATA_HOLD};
    std::ranges::sort(expected);
    EXPECT_EQ(types, expected);

    // In one list per kind, in the report's order whatever the order given, with the summary.
    std::vector<std::string> tokens = *sta::util::split_tcl_list(f.tokens(id));
    std::ranges::reverse(tokens);
    const std::string stored = sta::util::join_tcl_list(tokens), text = f.report({"-stored", stored});
    EXPECT_EQ(f.body({"-stored", stored}), f.body({"-check", "both"}));
    EXPECT_TRUE(f.body({"-stored", stored}).starts_with("Summary\n")) << text;
    EXPECT_FALSE(f.report({"-stored", tokens.front()}).contains("Summary"));
    EXPECT_TRUE(f.body({"-stored", stored, "-list"}).contains("Clock gating setup paths\n"));
    const std::string missing = "Pulse width, period and skew checks aren't stored: \"sta_paths -check {pulse_width period skew}\" reports them.\n";
    EXPECT_TRUE(text.contains(missing)) << text;
    EXPECT_TRUE(f.report({"-stored", ""}).contains(missing));
    EXPECT_FALSE(f.report({}).contains("aren't stored"));
    EXPECT_TRUE(f.report({"-check", "pulse_width period skew"}).contains("high pulse width"));
    // Two of a kind out of order: the summary has the worse.
    const std::string two = f.tokens(f.update({"-check", "both", "-count", "2", "-per_endpoint", "2"}));
    std::vector<std::string> worst_last = *sta::util::split_tcl_list(two);
    std::ranges::reverse(worst_last);
    const std::string there = f.body({"-stored", two}), back = f.body({"-stored", sta::util::join_tcl_list(worst_last)});
    const auto slacks = [](const std::string &body)
    {
        std::vector<std::string> out;
        const std::string summary = body.substr(0, body.find("\nPath 0"));
        for (std::size_t at = 0; (at = summary.find('\n', at)) != std::string::npos; ++at)
            out.push_back(summary.substr(at + 1, summary.find(' ', at + 1) - at - 1));
        return out;
    };
    EXPECT_EQ(slacks(there), slacks(back));
    EXPECT_NE(there.substr(0, there.find("\nPath 0")), back.substr(0, back.find("\nPath 0")));
}

// Slews are what a report shows, whatever the thresholds are later.
TEST(Snapshot, SlewsKeepTheirThresholds)
{
    Snapshots f("reg2reg");
    constrain(f);
    const std::string stored = f.tokens(f.update());
    const Args args{"-stored", stored, "-columns", "slew"};
    const std::string before = f.body(args);
    f.option("transition_lower_pct", "30");
    EXPECT_EQ(f.body(args), before);
}

// More objects than the change log has room for: deleting them isn't a reason to link
// the design again.
TEST(Snapshot, ManyPaths)
{
    const bool bench = std::getenv("STA_BENCH") != nullptr;
    constexpr int rows = 1000, stages = 22;
    std::string v = "module many (clk, d, q);\n  input clk;\n  input [999:0] d;\n  output [999:0] q;\n";
    for (int i = 0; i < rows; ++i)
    {
        v += std::format("  wire s{}_0;\n  DFF_X1 a{} (.D(d[{}]), .CK(clk), .Q(s{}_0));\n", i, i, i, i);
        for (int k = 0; k < stages; ++k)
            v += std::format("  wire s{0}_{2};\n  INV_X1 g{0}_{1} (.A(s{0}_{1}), .Z(s{0}_{2}));\n", i, k, k + 1);
        v += std::format("  DFF_X1 b{} (.D(s{}_{}), .CK(clk), .Q(q[{}]));\n", i, i, stages, i);
    }
    Snapshots f("many", v + "endmodule\n");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk"});
    f.slacks();
    const auto before = f.timed;
    const Args args{"-check", "setup", "-count", "1000"};
    const auto timed = [&]
    {
        const auto start = std::chrono::steady_clock::now();
        const le::StaSnapshotId id = f.update(args);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        EXPECT_EQ(f.paths(id).size(), 1000u);
        EXPECT_FALSE(f.stale(id));
        return ms;
    };
    const double first = timed();
    EXPECT_GT(f.objects()[3], 45000u);
    double again = 0;
    for (int i = 0; i < 3; ++i)
        again = timed();
    f.slacks();
    EXPECT_EQ(f.timed, before);
    if (bench)
        std::cout << std::format("{} points: {:.0f} ms, {:.0f} ms with an older one to delete\n", f.objects()[3], first, again);
}

TEST(Snapshot, TheSameWithManyThreads)
{
    std::string texts[2];
    for (int threads : {1, 8})
    {
        Snapshots f("multiclock");
        f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.5 [get_ports clk_b]"});
        f.session.write().set_max_concurrency(threads);
        texts[threads == 8] = f.body({"-stored", f.tokens(f.update({"-check", "both", "-per_endpoint", "5"})), "-with_clocks"});
    }
    EXPECT_EQ(texts[0], texts[1]);
}
