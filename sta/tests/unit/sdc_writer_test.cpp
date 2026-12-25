// sta_write_sdc, compiled constraints and the
// invalidation table (STA-036, plan §5.4.7, §5.4.4, §5.12.1).

#include "engine/engine.hpp"
#include "incremental/invalidation.hpp"
#include "sdc/compiled.hpp"
#include "sdc/constraint_util.hpp"
#include "sdc/writer.hpp"
#include "sdc_fixture.hpp"
#include "util/tcl_list.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <format>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
    using sta::test::SdcFixture;

    // One command of every constraint class, on the hier design.
    const char *const every_class[] = {
        "create_clock -name clk -period 1 -waveform {0 0.4} [get_ports clk]",
        "create_clock -name v -period 2",
        "create_generated_clock -name g -source [get_ports clk] -divide_by 2 -comment {div two} [get_pins u_mid1/u_leaf/u_ff/Q]",
        "set_clock_latency -source -early 0.1 [get_clocks clk]",
        "set_clock_latency 0.2 -clock clk [get_pins u_mid1/u_leaf/u_ff/CK]",
        "set_clock_uncertainty -setup 0.05 [get_clocks clk]",
        "set_clock_uncertainty -from [get_clocks clk] -to [get_clocks v] -hold 0.02",
        "set_clock_transition -rise 0.03 [get_clocks clk]",
        "set_propagated_clock [get_clocks clk]",
        "set_clock_groups -asynchronous -group [get_clocks clk] -group [get_clocks v]",
        "set_sense -type clock -positive -clocks [get_clocks clk] [get_pins u_out/A]",
        "set_ideal_network -no_propagate [get_ports d]",
        "set_ideal_latency 0.1 [get_ports d]",
        "set_ideal_transition -max 0.2 [get_ports d]",
        "set_clock_gating_check -setup 0.1 -high [get_cells u_out]",
        "set_min_pulse_width -low 0.3 [get_clocks clk]",
        "set_max_time_borrow 0.2 [get_clocks clk]",
        "set_clock_jitter -clock [get_clocks clk] -cycle 0.01",
        "set_input_delay 0.2 -clock clk [get_ports d]",
        "set_input_delay -max 0.3 -clock clk [get_ports d]",
        "set_output_delay 0.1 -clock clk -reference_pin [get_pins u_mid1/u_leaf/u_ff/CK] [get_ports q1]",
        "set_load 0.01 [concat [get_ports q2] [get_nets m1]]",
        "set_driving_cell -lib_cell BUF_X1 -input_transition_rise 0.05 [get_ports d]",
        "set_drive 0.5 [get_ports clk]",
        "set_input_transition -fall 0.04 [get_ports d]",
        "set_fanout_load 2 [get_ports q1]",
        "set_port_fanout_number 3 [get_ports q1]",
        "set_resistance 0.1 [get_nets m1]",
        "set_max_transition 0.5 [current_design]",
        "set_max_capacitance 0.2 [get_ports q1]",
        "set_max_fanout 8 [current_design]",
        "set_case_analysis 0 [get_ports d]",
        "set_logic_one [get_pins u_mid1/u_leaf/u_ff/D]",
        "set_disable_timing -from A -to Z [get_cells u_out]",
        "set_disable_timing [get_lib_cells BUF_X1]",
        "set_data_check -from [get_pins u_out/A] -to [get_pins u_mid1/u_leaf/u_ff/D] -setup 0.1",
        "set_timing_derate -late 1.05",
        "set_timing_derate -early -cell_delay 0.95 [get_cells u_out]",
        "set_false_path -from [get_clocks clk] -rise_through [get_pins u_out/A] -to [get_ports q1] -comment async",
        "set_multicycle_path 2 -setup -end -to [get_pins u_mid1/u_leaf/u_ff/D]",
        "set_max_delay 2 -from [get_ports d] -to [get_ports q2]",
        "group_path -name ins -weight 2 -from [get_ports d]",
        "set_operating_conditions -analysis_type bc_wc typical",
        "set_wire_load_mode enclosed",
        "set_voltage 0.9 -min 0.95 -object_list {VDD}",
        "create_voltage_area -name va -coordinate {0 0 10 10} [get_cells u_mid1]",
        "set_level_shifter_strategy -rule low_to_high",
        "set_max_dynamic_power 2 mW",
        "set_max_area 100",
    };

    std::string write(SdcFixture &f)
    {
        le::ext::ReadView view = f.session.read();
        return sta::sdc::write_sdc(view.root(), f.mode, sta::sdc::tokens_of(view));
    }

    // Reads SDC text back, a line at a time.
    void read(SdcFixture &f, const std::string &text)
    {
        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line))
        {
            if (line.empty() || line.starts_with("set sdc_version"))
                continue;
            auto result = f.run(line);
            ASSERT_TRUE(result) << line << ": " << result.error().text;
        }
    }

    sta::sdc::CompiledSdc compile(SdcFixture &f)
    {
        le::ext::ReadView view = f.session.read();
        return sta::sdc::CompiledSdc::compile(view.root(), f.mode, f.netlist);
    }
}

TEST(SdcWriter, RoundTripEveryClass)
{
    SdcFixture f;
    for (const char *command : every_class)
        ASSERT_TRUE(f.run(command)) << command;
    const std::string first = write(f);
    EXPECT_TRUE(first.starts_with("set sdc_version 2.2\nset_units -time ns -capacitance pF -resistance kohm"));
    // One line per command (the level shifter writes two: strategy and threshold).
    EXPECT_EQ(std::ranges::count(first, '\n'), static_cast<long>(std::size(every_class)) + 2 + 1);
    EXPECT_NE(first.find("create_generated_clock -name g -source [get_ports {clk}] -divide_by 2 -comment {div two} [get_pins {u_mid1/u_leaf/u_ff/Q}]"),
              std::string::npos)
        << first;
    EXPECT_NE(first.find("set_load 0.01 [concat [get_ports {q2}] [get_nets {m1}]]"), std::string::npos) << first;
    EXPECT_NE(first.find("set_false_path -comment async -from [get_clocks {clk}] -rise_through [get_pins {u_out/A}] -to [get_ports {q1}]"),
              std::string::npos)
        << first;
    EXPECT_NE(first.find("set_input_delay -clock [get_clocks {clk}] -min 0.2 [get_ports {d}]"), std::string::npos) << first;

    SdcFixture g;
    read(g, first);
    const std::string second = write(g);
    EXPECT_EQ(first, second);
    EXPECT_TRUE(compile(f).same_as(compile(g)));
}

// Names with a '/' or a '\' of their own, as a flattened netlist has, at the top
// and in a block, are written as get_* take them.
TEST(SdcWriter, NamesWithSlashes)
{
    const char *const design = R"(
module inner (a, z);
  input a;
  output z;
  wire \m/1 ;
  BUF_X1 \g/1 (.A(a), .Z(\m/1 ));
  INV_X1 g2 (.A(\m/1 ), .Z(z));
endmodule
module slashes (clk, \d/in , q);
  input clk, \d/in ;
  output q;
  wire \n/1 , \n/2 , n3;
  BUF_X1 \u/slash (.A(\d/in ), .Z(\n/1 ));
  BUF_X1 \back\slash (.A(\n/1 ), .Z(\n/2 ));
  inner \b/k (.a(\n/2 ), .z(n3));
  BUF_X1 o (.A(n3), .Z(q));
endmodule
)";
    SdcFixture f("slashes", design);
    for (const char *command : {"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d/in]",
                                "set_disable_timing -from A -to Z [get_cells {u/slash back\\slash b/k/g/1}]", "set_load 0.01 [get_nets {n/1 b/k/m/1}]",
                                "set_false_path -through [get_pins {u/slash/A b/k/g/1/Z}]", "set_timing_derate -late 1.1 [get_cells b/k]"})
        ASSERT_TRUE(f.run(command)) << command;
    const std::string first = write(f);
    for (const char *names : {"[get_ports {d/in}]", "u/slash ", "b/k/g/1", "[get_nets {n/1 b/k/m/1}]", "[get_pins {u/slash/A b/k/g/1/Z}]", "[get_cells {b/k}]"})
        EXPECT_TRUE(first.contains(names)) << names << "\n" << first;
    SdcFixture g("slashes", design);
    read(g, first);
    EXPECT_EQ(write(g), first);
    EXPECT_TRUE(compile(f).same_as(compile(g)));
    EXPECT_EQ(g.logged("STA-SDC-028"), 0u);
}

TEST(SdcWriter, UnitsAndEdits)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("set_units -time ps -capacitance fF"));
    ASSERT_TRUE(f.run("create_clock -name clk -period 1000 [get_ports clk]"));
    ASSERT_TRUE(f.run("set_load 5 [get_ports q1]"));
    {
        le::ext::WriteView view = f.session.write("edit");
        le::StaClockChanges changes;
        changes.period = 2e-9;
        changes.waveform = std::vector<double>{0, 1e-9};
        ASSERT_TRUE(view.update_sta_clock(view.root().get_sta_mode_clocks(f.mode).front(), changes));
    }
    const std::string text = write(f);
    EXPECT_NE(text.find("set_units -time ps -capacitance fF"), std::string::npos) << text;
    EXPECT_NE(text.find("create_clock -name clk -period 2000 -waveform {0 1000} [get_ports {clk}]"), std::string::npos) << text;
    EXPECT_NE(text.find("set_load 5 [get_ports {q1}]"), std::string::npos) << text;
    SdcFixture g;
    read(g, text);
    EXPECT_EQ(write(g), text);
}

// Fields that hold settings SDC has no option for aren't written.
TEST(SdcWriter, WritesOnlySdc)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("group_path -name g -weight 2 -to q1"));
    ASSERT_TRUE(f.run("set_false_path -to q1"));
    const std::string before = write(f);
    {
        le::ext::WriteView view = f.session.write("edit");
        le::StaPathGroupChanges group;
        group.critical_range = 1e-10;
        ASSERT_TRUE(view.update_sta_path_group(view.root().get_sta_mode_path_groups(f.mode).front(), group));
        le::StaExceptionChanges exception;
        exception.reset_path = true;
        ASSERT_TRUE(view.update_sta_exception(view.root().get_sta_mode_exceptions(f.mode).back(), exception));
    }
    EXPECT_EQ(write(f), before);
    SdcFixture g;
    read(g, before);
    EXPECT_EQ(write(g), before);
}

TEST(SdcWriter, DeletedClock)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("create_clock -name clk -period 1 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_clock -name v -period 2"));
    ASSERT_TRUE(f.run("set_input_delay 0.1 -clock clk [get_ports d]"));
    STA_DELETE(f, clock, clocks, sta::test::named("v"));
    const auto compiled = compile(f);
    ASSERT_EQ(compiled.clocks().size(), 1u);
    EXPECT_EQ(compiled.clocks()[0].name, "clk");
    EXPECT_EQ(compiled.clocks()[0].sources.size(), 1u);
}

TEST(SdcWriter, CompiledPatchMatchesCompile)
{
    SdcFixture f;
    le::ext::ExtensionContext ctx(f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    auto compiled_now = [&] {
        le::ext::ReadView view = f.session.read();
        return engine->compiled_sdc(view, f.mode);
    };
    auto fresh = [&] {
        le::ext::ReadView view = f.session.read();
        return sta::sdc::CompiledSdc::compile(view.root(), f.mode, engine->linked_netlist());
    };
    ASSERT_TRUE(f.run("create_clock -name clk -period 1 [get_ports clk]"));
    const auto first = compiled_now();
    ASSERT_TRUE(first);
    EXPECT_EQ(first->clocks().size(), 1u);
    // Patched from the changes since: a delay, an exception with points, an edit, a delete.
    ASSERT_TRUE(f.run("set_input_delay 0.1 -clock clk [get_ports d]"));
    ASSERT_TRUE(f.run("set_false_path -from [get_ports d] -through [get_pins u_out/A] -to [get_ports q1]"));
    ASSERT_TRUE(f.run("create_clock -name v -period 2"));
    {
        le::ext::WriteView view = f.session.write("edit");
        le::StaClockChanges changes;
        changes.period = 3e-9;
        changes.waveform = std::vector<double>{0, 1.5e-9};
        ASSERT_TRUE(view.update_sta_clock(view.root().get_sta_mode_clocks(f.mode)[1], changes));
        ASSERT_TRUE(view.delete_sta_io_delay(view.root().get_sta_mode_io_delays(f.mode).front()));
    }
    const auto patched = compiled_now();
    EXPECT_NE(patched, first);
    EXPECT_TRUE(patched->same_as(fresh()));
    EXPECT_DOUBLE_EQ(patched->clock("v")->period, 3e-9);
    const auto exceptions = patched->of(le::ChangeKlass::StaException);
    ASSERT_EQ(exceptions.size(), 1u);
    ASSERT_EQ(exceptions[0]->points.size(), 3u);
    EXPECT_EQ(exceptions[0]->points[1].pins.size(), 1u);
    EXPECT_FALSE(exceptions[0]->points[1].unresolved);
    EXPECT_TRUE(patched->of(le::ChangeKlass::StaIoDelay).empty());
    // Undo is a change too.
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_TRUE(compiled_now()->same_as(fresh()));
    EXPECT_EQ(compiled_now()->of(le::ChangeKlass::StaIoDelay).size(), 1u);
}

TEST(SdcWriter, EveryStaClassHasAnInvalidation)
{
    using K = le::ChangeKlass;
    for (auto k = static_cast<std::uint16_t>(K::StaAnalysis); k < static_cast<std::uint16_t>(K::None); ++k)
        EXPECT_TRUE(sta::incremental::invalidation(static_cast<K>(k)).has_value()) << "ChangeKlass " << k;
    // Whether a change makes stored results stale: every class but the results and
    // the SPICE setup, which timing doesn't read.
    for (auto k = static_cast<std::uint16_t>(K::StaAnalysis); k < static_cast<std::uint16_t>(K::None); ++k)
    {
        const K klass = static_cast<K>(k);
        const bool spice = klass == K::StaSpiceSetup || klass == K::StaSpiceModel || klass == K::StaSpiceCorner || klass == K::StaSpiceSupply || klass == K::StaSpicePinMap;
        EXPECT_NE(sta::incremental::is_input_class(klass), spice || sta::incremental::is_result_class(klass)) << "ChangeKlass " << k;
    }
    EXPECT_EQ(sta::incremental::invalidation(K::StaClock), sta::incremental::Scope::clock_network);
    EXPECT_EQ(sta::incremental::invalidation(K::StaIoDelay), sta::incremental::Scope::port_fanout);
    EXPECT_EQ(sta::incremental::invalidation(K::StaCaseAnalysis), sta::incremental::Scope::edge_enables);
    EXPECT_EQ(sta::incremental::invalidation(K::StaExceptionPoint), sta::incremental::Scope::exception_cones);
    EXPECT_EQ(sta::incremental::invalidation(K::StaDerate), sta::incremental::Scope::delays);
    EXPECT_EQ(sta::incremental::invalidation(K::StaSpiceSetup), sta::incremental::Scope::none);
    EXPECT_FALSE(sta::incremental::invalidation(K::Layer).has_value());
}

TEST(SdcWriter, NestedLists)
{
    // [list [get_ports a] [get_ports {b[0]}]] nests one-element lists, as write_sdc output often does.
    SdcFixture f;
    ASSERT_TRUE(f.run("set_load 0.02 {{port:q1} {{port:q2}}}"));
    const auto loads = STA_ALL(f, port_load, port_loads);
    ASSERT_EQ(loads.size(), 1u);
    EXPECT_EQ(loads[0].ports.size(), 2u);
}

// Random I/O delays on lists that share ports: what the mode holds is what a
// table of each port's delays says, before and after writing and reading back.
TEST(SdcWriter, IoDelaysMatchATable)
{
    using Edge = std::pair<std::string, bool>;
    // By output, port and (rise|fall) x (min|max) case: the delay for each clock edge.
    using Table = std::map<std::tuple<bool, std::string, int>, std::map<Edge, double>>;
    const char *const ports[] = {"clk", "d", "q1", "q2"};
    for (unsigned seed = 1; seed <= 20; ++seed)
    {
        std::mt19937 random(seed);
        auto pick = [&](unsigned n) { return random() % n; };
        SdcFixture f, g;
        Table expected;
        auto held = [](SdcFixture &x)
        {
            Table out;
            for (const auto &d : STA_ALL(x, io_delay, io_delays))
                for (const std::string &port : d.objects)
                    for (int c = 0; c < 4; ++c)
                        if (sta::sdc::cover(d.rf, d.min_max) >> c & 1u)
                        {
                            const auto [it, added] = out[{d.output, port, c}].try_emplace(Edge{d.clock, d.clock_fall}, d.value);
                            EXPECT_TRUE(added) << "two delays on " << port;
                        }
            return out;
        };
        for (const char *command : {"create_clock -name a -period 10", "create_clock -name b -period 7"})
            ASSERT_TRUE(f.run(command));
        for (int step = 0; step < 25; ++step)
        {
            const bool output = pick(2), fall = pick(3) == 0, add = pick(2);
            const std::string clock = pick(2) ? "a" : "b";
            const unsigned rf = pick(3), mm = pick(3);
            std::vector<std::string> chosen;
            for (const char *port : ports)
                if (pick(2))
                    chosen.push_back(port);
            if (chosen.empty())
                chosen.push_back("d");
            std::ranges::shuffle(chosen, random);
            const std::string command =
                std::format("set_{}_delay {} -clock {}{}{}{}{} [get_ports {{{}}}]", output ? "output" : "input", step + 1, clock, fall ? " -clock_fall" : "",
                            rf == 1 ? " -rise" : rf == 2 ? " -fall" : "", mm == 1 ? " -min" : mm == 2 ? " -max" : "", add ? " -add_delay" : "",
                            sta::util::join_tcl_list(chosen));
            ASSERT_TRUE(f.run(command)) << command;
            for (const std::string &port : chosen)
                for (int c = 0; c < 4; ++c)
                {
                    if ((rf && (c < 2) != (rf == 1)) || (mm && (c % 2 == 0) != (mm == 1)))
                        continue;
                    auto &delays = expected[{output, port, c}];
                    if (!add)
                        delays.clear();
                    delays[{clock, fall}] = (step + 1) * 1e-9;
                }
            ASSERT_EQ(held(f), expected) << "seed " << seed << ", " << command;
        }
        const std::string text = write(f);
        read(g, text);
        EXPECT_EQ(write(g), text);
        Table again = held(g);
        ASSERT_EQ(again.size(), expected.size());
        for (const auto &[key, delays] : expected)
            for (const auto &[edge, value] : delays)
                EXPECT_NEAR(again[key][edge], value, 1e-18);
    }
}
