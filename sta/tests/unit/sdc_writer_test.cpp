// sta_write_sdc, the remove/reset commands, compiled constraints and the
// invalidation table (STA-036, plan §5.4.7, §5.4.4, §5.12.1).

#include "engine/engine.hpp"
#include "incremental/invalidation.hpp"
#include "sdc/compiled.hpp"
#include "sdc/writer.hpp"
#include "sdc_fixture.hpp"
#include "util/tcl_list.hpp"

#include <gtest/gtest.h>

#include <sstream>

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

TEST(SdcWriter, RemoveCommands)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("create_clock -name clk -period 1 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_clock -name v -period 2"));
    ASSERT_TRUE(f.run("set_input_delay 0.1 -clock clk [get_ports {d clk}]"));
    // The named port leaves the delay; the other keeps it.
    auto removed = f.run("old_undo_input_delay [get_ports d]");
    ASSERT_TRUE(removed);
    EXPECT_EQ(*removed, "1");
    auto delays = STA_ALL(f, io_delay, io_delays);
    ASSERT_EQ(delays.size(), 1u);
    EXPECT_EQ(delays[0].objects, std::vector<std::string>{"clk"});
    // -max removes only the max cases.
    ASSERT_TRUE(f.run("old_undo_input_delay -max clk"));
    delays = STA_ALL(f, io_delay, io_delays);
    ASSERT_EQ(delays.size(), 1u);
    EXPECT_EQ(delays[0].min_max, le::StaMinMax::MIN);
    EXPECT_EQ(delays[0].sequence, 3);  // kept

    ASSERT_TRUE(f.run("set_clock_latency 0.1 [get_clocks {clk v}]"));
    ASSERT_TRUE(f.run("set_clock_latency -source 0.2 [get_clocks clk]"));
    ASSERT_TRUE(f.run("old_undo_clock_latency [get_clocks clk]"));  // not the source latency
    auto latencies = STA_ALL(f, clock_latency, clock_latencies);
    ASSERT_EQ(latencies.size(), 2u);
    EXPECT_EQ(latencies[0].clocks, std::vector<std::string>{"clk"});
    EXPECT_TRUE(latencies[0].source_latency);
    EXPECT_EQ(latencies[1].clocks, std::vector<std::string>{"v"});

    ASSERT_TRUE(f.run("set_clock_groups -name g1 -asynchronous -group clk -group v"));
    ASSERT_TRUE(f.run("old_undo_clock_groups -asynchronous -name g1"));
    EXPECT_TRUE(STA_ALL(f, clock_groups, clock_groups).empty());
    ASSERT_TRUE(f.run("set_case_analysis 1 [get_ports d]"));
    ASSERT_TRUE(f.run("old_undo_case_analysis d"));
    EXPECT_TRUE(STA_ALL(f, case_analysis, case_analyses).empty());
    ASSERT_TRUE(f.run("set_disable_timing -from A -to Z u_out"));
    ASSERT_TRUE(f.run("old_undo_disable_timing u_out"));  // -from/-to must match
    EXPECT_EQ(STA_ALL(f, disable_timing, disabled_timings).size(), 1u);
    ASSERT_TRUE(f.run("old_undo_disable_timing -from A -to Z u_out"));
    EXPECT_TRUE(STA_ALL(f, disable_timing, disabled_timings).empty());
    ASSERT_TRUE(f.run("set_timing_derate 1.1"));
    ASSERT_TRUE(f.run("old_undo_timing_derate"));
    EXPECT_TRUE(STA_ALL(f, derate, derates).empty());
    ASSERT_TRUE(f.run("set_data_check -from u_out/A -to u_mid1/u_leaf/u_ff/D 0.1"));
    ASSERT_TRUE(f.run("old_undo_data_check -from u_out/A -to u_mid1/u_leaf/u_ff/D"));
    EXPECT_TRUE(STA_ALL(f, data_check, data_checks).empty());
    ASSERT_TRUE(f.run("set_driving_cell -lib_cell BUF_X1 d"));
    ASSERT_TRUE(f.run("old_undo_driving_cell d"));
    EXPECT_TRUE(STA_ALL(f, driving_cell, driving_cells).empty());

    ASSERT_TRUE(f.run("create_generated_clock -name g -source clk -divide_by 2 u_mid1/u_leaf/u_ff/Q"));
    ASSERT_TRUE(f.run("old_undo_generated_clock clk"));  // not generated: kept
    EXPECT_EQ(STA_ALL(f, clock, clocks).size(), 3u);
    ASSERT_TRUE(f.run("old_undo_generated_clock -all"));
    EXPECT_EQ(STA_ALL(f, clock, clocks).size(), 2u);
    ASSERT_TRUE(f.run("old_undo_clock v"));
    EXPECT_EQ(STA_ALL(f, clock, clocks).size(), 1u);
    EXPECT_EQ(f.error("old_undo_clock"), "STA-SDC-006");
    EXPECT_EQ(f.error("old_undo_clock_groups -asynchronous"), "STA-SDC-006");
}

TEST(SdcWriter, RemoveClockMatchesDelete)
{
    SdcFixture a, b;
    for (SdcFixture *f : {&a, &b})
    {
        ASSERT_TRUE(f->run("create_clock -name clk -period 1 [get_ports clk]"));
        ASSERT_TRUE(f->run("create_clock -name v -period 2"));
        ASSERT_TRUE(f->run("set_input_delay 0.1 -clock clk [get_ports d]"));
    }
    ASSERT_TRUE(a.run("old_undo_clock [get_clocks v]"));
    {
        le::ext::WriteView view = b.session.write("delete");
        const auto ids = view.root().get_sta_mode_clocks(b.mode);
        ASSERT_TRUE(view.delete_sta_clock(ids[1]));
    }
    const auto ca = compile(a), cb = compile(b);
    EXPECT_TRUE(ca.same_as(cb));
    ASSERT_EQ(ca.clocks().size(), 1u);
    EXPECT_EQ(ca.clocks()[0].name, "clk");
    EXPECT_EQ(ca.clocks()[0].sources.size(), 1u);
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
    EXPECT_EQ(sta::incremental::invalidation(K::StaClock), sta::incremental::Scope::clock_network);
    EXPECT_EQ(sta::incremental::invalidation(K::StaIoDelay), sta::incremental::Scope::port_fanout);
    EXPECT_EQ(sta::incremental::invalidation(K::StaCaseAnalysis), sta::incremental::Scope::edge_enables);
    EXPECT_EQ(sta::incremental::invalidation(K::StaExceptionPoint), sta::incremental::Scope::exception_cones);
    EXPECT_EQ(sta::incremental::invalidation(K::StaDerate), sta::incremental::Scope::delays);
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
