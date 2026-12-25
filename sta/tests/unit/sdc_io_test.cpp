// SDC I/O delay and environment commands (STA-033, plan §5.4.5): options to
// fields, -add_delay versus a plain repeat, min/max/rise/fall splitting,
// design-wide limits, and the inconsistencies each command refuses.

#include "sdc_fixture.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <format>
#include <map>
#include <string>
#include <vector>

namespace
{
    using sta::test::SdcFixture;
    constexpr double ns = 1e-9;
    constexpr double pf = 1e-12;
    using RF = le::StaRiseFall;
    using MM = le::StaMinMax;

    struct Case
    {
        RF rf;
        MM mm;
        double value;
        friend bool operator==(const Case &, const Case &) = default;
    };

    template <typename Data>
    std::vector<Case> cases(const std::vector<Data> &objects)
    {
        std::vector<Case> out;
        for (const auto &d : objects)
            out.push_back({d.rf, d.min_max, d.value});
        return out;
    }

    void print_to(const Case &c, std::ostream *os) { *os << "{" << static_cast<int>(c.rf) << "," << static_cast<int>(c.mm) << "," << c.value << "}"; }
}

TEST(SdcIo, InputOutputDelays)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_clock -name v -period 10"));
    ASSERT_TRUE(f.run("set_input_delay 2 -clock clk -network_latency_included [get_ports d]"));
    auto delays = STA_ALL(f, io_delay, io_delays);
    ASSERT_EQ(delays.size(), 1u);
    EXPECT_FALSE(delays[0].output);
    EXPECT_EQ(delays[0].clock, "clk");
    EXPECT_EQ(delays[0].objects, std::vector<std::string>{"d"});
    EXPECT_EQ(delays[0].ports.size(), 1u);
    EXPECT_TRUE(delays[0].network_latency_included);
    EXPECT_DOUBLE_EQ(delays[0].value, 2 * ns);

    // -max replaces only the max cases: the old object keeps min.
    ASSERT_TRUE(f.run("set_input_delay -max 3 -clock clk d"));
    EXPECT_EQ(cases(STA_ALL(f, io_delay, io_delays)), (std::vector<Case>{{RF::BOTH, MM::MIN, 2 * ns}, {RF::BOTH, MM::MAX, 3 * ns}}));
    // -rise -min splits the min object into fall-min.
    ASSERT_TRUE(f.run("set_input_delay -rise -min 1 -clock clk d"));
    EXPECT_EQ(cases(STA_ALL(f, io_delay, io_delays)),
              (std::vector<Case>{{RF::BOTH, MM::MAX, 3 * ns}, {RF::FALL, MM::MIN, 2 * ns}, {RF::RISE, MM::MIN, 1 * ns}}));
    // -add_delay relative to another clock adds; relative to the same clock edge it replaces.
    ASSERT_TRUE(f.run("set_input_delay 4 -clock v -add_delay d"));
    EXPECT_EQ(STA_ALL(f, io_delay, io_delays).size(), 4u);
    ASSERT_TRUE(f.run("set_input_delay 5 -clock v -add_delay d"));
    auto after = STA_ALL(f, io_delay, io_delays);
    ASSERT_EQ(after.size(), 4u);
    EXPECT_DOUBLE_EQ(after.back().value, 5 * ns);
    // A plain repeat replaces every delay on the port, whatever its clock.
    ASSERT_TRUE(f.run("set_input_delay 6 -clock clk d"));
    EXPECT_EQ(cases(STA_ALL(f, io_delay, io_delays)), (std::vector<Case>{{RF::BOTH, MM::BOTH, 6 * ns}}));
    // Output delays are apart from input delays.
    ASSERT_TRUE(f.run("set_output_delay 1 -clock clk -clock_fall -reference_pin [get_pins u_mid1/u_leaf/u_ff/CK] [get_ports {q1 q2}]"));
    delays = STA_ALL(f, io_delay, io_delays);
    ASSERT_EQ(delays.size(), 2u);
    EXPECT_TRUE(delays[1].output);
    EXPECT_TRUE(delays[1].clock_fall);
    EXPECT_EQ(delays[1].reference_object, "u_mid1/u_leaf/u_ff/CK");
    EXPECT_TRUE(delays[1].reference_pin.id.valid());
    EXPECT_EQ(f.error("set_input_delay 1 -clock_fall d"), "STA-SDC-041");
    EXPECT_EQ(f.error("set_input_delay 1 -clock {clk v} d"), "STA-SDC-041");
    EXPECT_EQ(f.error("set_input_delay 1 -clock nope d"), "STA-SDC-025");
    EXPECT_EQ(f.error("set_input_delay 1"), "STA-SDC-006");
}

TEST(SdcIo, LoadsDrivesTransitions)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("set_load 0.05 [get_ports q1]"));
    ASSERT_TRUE(f.run("set_load -min 0.01 q1"));
    ASSERT_TRUE(f.run("set_load -wire_load 0.02 q1"));  // a separate quantity
    ASSERT_TRUE(f.run("set_load 0.003 [get_nets m1]"));
    auto loads = STA_ALL(f, port_load, port_loads);
    ASSERT_EQ(loads.size(), 4u);
    EXPECT_EQ(cases(std::vector{loads[0], loads[1]}), (std::vector<Case>{{RF::BOTH, MM::MAX, 0.05 * pf}, {RF::BOTH, MM::MIN, 0.01 * pf}}));
    EXPECT_TRUE(loads[2].wire_load);
    EXPECT_EQ(loads[3].nets.size(), 1u);
    // SDC 2.2's -rise/-fall; in a 2.1 file they warn.
    ASSERT_TRUE(f.run("set_load -rise 0.06 q2", "2.1"));
    EXPECT_EQ(f.logged("STA-SDC-010"), 1u);
    EXPECT_EQ(f.error("set_load -1 q1"), "STA-SDC-038");

    ASSERT_TRUE(f.run("set_driving_cell -lib_cell BUF_X1 -input_transition_rise 0.1 -dont_scale [get_ports d]"));
    auto driving = STA_ALL(f, driving_cell, driving_cells);
    ASSERT_EQ(driving.size(), 1u);
    EXPECT_EQ(driving[0].lib_cell, "BUF_X1");
    EXPECT_EQ(driving[0].library, "sta_tt_0p9v");
    EXPECT_EQ(driving[0].pin, "Z");  // its only output
    EXPECT_DOUBLE_EQ(driving[0].input_transition_rise, 0.1 * ns);
    EXPECT_TRUE(driving[0].dont_scale);
    ASSERT_TRUE(f.run("set_driving_cell -lib_cell sta_tt_0p9v/NAND2_X1 -pin Z -from_pin B -max d"));
    EXPECT_EQ(STA_ALL(f, driving_cell, driving_cells).size(), 2u);  // BUF_X1 keeps min
    EXPECT_EQ(f.error("set_driving_cell -lib_cell NOPE d"), "STA-SDC-042");
    EXPECT_EQ(f.error("set_driving_cell -lib_cell BUF_X1 -pin A d"), "STA-SDC-042");
    EXPECT_EQ(f.error("set_driving_cell -lib_cell NAND2_X1 -from_pin Z d"), "STA-SDC-042");
    EXPECT_EQ(f.error("set_driving_cell -lib_cell BUF_X1 -multiply_by 2 d"), "STA-SDC-002");  // not SDC's
    EXPECT_EQ(f.error("set_driving_cell d"), "STA-SDC-042");

    ASSERT_TRUE(f.run("set_drive 0.5 [get_ports clk]"));
    EXPECT_DOUBLE_EQ(STA_ALL(f, drive, drives)[0].value, 500.0);  // kohm
    ASSERT_TRUE(f.run("set_input_transition -fall 0.2 d"));
    ASSERT_TRUE(f.run("set_input_transition 0.3 d"));
    EXPECT_EQ(cases(STA_ALL(f, input_transition, input_transitions)), (std::vector<Case>{{RF::BOTH, MM::BOTH, 0.3 * ns}}));
    ASSERT_TRUE(f.run("set_fanout_load 2 q1"));
    ASSERT_TRUE(f.run("set_port_fanout_number 3 q1"));
    ASSERT_TRUE(f.run("set_resistance -max 0.1 m1"));
    EXPECT_DOUBLE_EQ(STA_ALL(f, resistance, resistances)[0].value, 100.0);
    EXPECT_EQ(f.error("set_port_fanout_number 1.5 q1"), "STA-SDC-005");
}

TEST(SdcIo, LimitsCaseDisableDataCheckDerate)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("create_clock -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("set_max_transition 0.5 [current_design]"));
    ASSERT_TRUE(f.run("set_max_transition 0.3 -clock_path [get_clocks clk]"));
    ASSERT_TRUE(f.run("set_max_capacitance 0.2 -data_path [get_ports q1]"));
    ASSERT_TRUE(f.run("set_min_capacitance 0.001 q1"));
    ASSERT_TRUE(f.run("set_max_fanout 8 hier"));
    auto limits = STA_ALL(f, drv_limit, drv_limits);
    ASSERT_EQ(limits.size(), 5u);
    EXPECT_EQ(limits[0].kind, le::StaDrvKind::MAX_TRANSITION);
    EXPECT_EQ(limits[0].objects, std::vector<std::string>{"[current_design]"});
    EXPECT_DOUBLE_EQ(limits[0].value, 0.5 * ns);
    EXPECT_TRUE(limits[1].clock_path);
    EXPECT_EQ(limits[1].clocks, std::vector<std::string>{"clk"});
    EXPECT_DOUBLE_EQ(limits[2].value, 0.2 * pf);
    EXPECT_EQ(limits[4].kind, le::StaDrvKind::MAX_FANOUT);
    EXPECT_DOUBLE_EQ(limits[4].value, 8.0);
    ASSERT_TRUE(f.run("set_max_transition 0.4 [current_design]"));  // replaces the first
    EXPECT_EQ(STA_ALL(f, drv_limit, drv_limits).size(), 5u);

    ASSERT_TRUE(f.run("set_case_analysis 0 [get_ports d]"));
    ASSERT_TRUE(f.run("set_case_analysis rising u_out/A"));
    ASSERT_TRUE(f.run("set_logic_one d"));  // replaces d's case
    ASSERT_TRUE(f.run("set_logic_dc q1"));
    auto cases_ = STA_ALL(f, case_analysis, case_analyses);
    ASSERT_EQ(cases_.size(), 3u);
    EXPECT_EQ(cases_[0].value, le::StaCaseValue::RISING);
    EXPECT_EQ(cases_[1].value, le::StaCaseValue::ONE);
    EXPECT_TRUE(cases_[1].logic);
    EXPECT_EQ(cases_[2].value, le::StaCaseValue::DONT_CARE);
    EXPECT_EQ(f.error("set_case_analysis 2 d"), "STA-SDC-046");

    ASSERT_TRUE(f.run("set_disable_timing -from A -to Z [get_cells u_out]"));
    ASSERT_TRUE(f.run("set_disable_timing [get_lib_cells BUF_X1]"));
    ASSERT_TRUE(f.run("set_disable_timing u_mid1/u_leaf/u_ff/D"));
    auto disabled = STA_ALL(f, disable_timing, disabled_timings);
    ASSERT_EQ(disabled.size(), 3u);
    EXPECT_EQ(disabled[0].from_pin, "A");
    EXPECT_EQ(disabled[0].cells.size(), 1u);
    EXPECT_EQ(disabled[1].lib_cells, std::vector<std::string>{"sta_tt_0p9v/BUF_X1"});
    EXPECT_EQ(disabled[2].pins.size(), 1u);
    EXPECT_EQ(f.error("set_disable_timing -from X u_out"), "STA-SDC-043");
    EXPECT_EQ(f.error("set_disable_timing -from A u_out/A"), "STA-SDC-043");
    EXPECT_EQ(f.error("set_disable_timing -from A u_mid1"), "STA-SDC-043");

    ASSERT_TRUE(f.run("set_data_check -rise_from u_out/A -to u_mid1/u_leaf/u_ff/D -setup 0.1"));
    auto checks = STA_ALL(f, data_check, data_checks);
    ASSERT_EQ(checks.size(), 1u);
    EXPECT_EQ(checks[0].from_rf, RF::RISE);
    EXPECT_EQ(checks[0].to_objects, std::vector<std::string>{"u_mid1/u_leaf/u_ff/D"});
    EXPECT_EQ(checks[0].setup_hold, le::StaSetupHold::SETUP);
    EXPECT_EQ(f.error("set_data_check -from u_out/A 0.1"), "STA-SDC-044");

    ASSERT_TRUE(f.run("set_timing_derate -late 1.05"));
    ASSERT_TRUE(f.run("set_timing_derate -early -cell_delay -data 0.95 [get_cells u_out]"));
    ASSERT_TRUE(f.run("set_timing_derate -late -increment 0.02 [get_lib_cells INV_X1]"));
    ASSERT_TRUE(f.run("set_timing_derate -late 1.1"));  // replaces the first
    auto derates = STA_ALL(f, derate, derates);
    ASSERT_EQ(derates.size(), 3u);
    EXPECT_EQ(derates[0].early_late, le::StaEarlyLate::EARLY);
    EXPECT_TRUE(derates[0].cell_delay);
    EXPECT_TRUE(derates[0].data);
    EXPECT_TRUE(derates[1].increment);
    EXPECT_DOUBLE_EQ(derates[2].value, 1.1);
    EXPECT_EQ(f.error("set_timing_derate 0"), "STA-SDC-038");
    ASSERT_TRUE(f.run("set_timing_derate -late -pocvm_subtract_sigma_factor_from_nominal 1.0"));
    EXPECT_EQ(f.logged("STA-SDC-045"), 1u);
}

TEST(SdcIo, UpdateChecks)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("set_load 0.05 q1"));
    ASSERT_TRUE(f.run("set_timing_derate 1.05"));
    le::ext::WriteView view = f.session.write("update");
    const auto load = view.root().get_sta_mode_port_loads(f.mode).front();
    le::StaPortLoadChanges negative;
    negative.value = -1e-15;
    EXPECT_FALSE(view.update_sta_port_load(load, negative));
    const auto derate = view.root().get_sta_mode_derates(f.mode).front();
    le::StaDerateChanges zero;
    zero.value = 0.0;
    EXPECT_FALSE(view.update_sta_derate(derate, zero));
}

// A new delay replaces an older list's on the objects it names, and only there.
TEST(SdcIo, DelaysOnPartOfAList)
{
    using Names = std::vector<std::string>;
    struct Found
    {
        Names objects;
        Case c;
        bool operator==(const Found &) const = default;
    };
    SdcFixture f;
    auto found = [&]
    {
        std::vector<Found> out;
        for (const auto &d : STA_ALL(f, io_delay, io_delays))
        {
            EXPECT_EQ(d.objects.size(), d.ports.size() + d.pins.size());
            out.push_back({d.objects, {d.rf, d.min_max, d.value}});
        }
        return out;
    };
    ASSERT_TRUE(f.run("create_clock -name clk -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("create_clock -name v -period 10"));
    ASSERT_TRUE(f.run("set_output_delay 5 -clock clk [get_ports {q1 q2}]"));
    ASSERT_TRUE(f.run("set_output_delay 1 -clock clk [get_ports q1]"));
    const std::vector<Found> split{{{"q2"}, {RF::BOTH, MM::BOTH, 5 * ns}}, {{"q1"}, {RF::BOTH, MM::BOTH, 1 * ns}}};
    EXPECT_EQ(found(), split);
    // Only the cases given: the rest of the old delay stays on both ports.
    ASSERT_TRUE(f.run("set_output_delay 4 -clock v [get_ports {q2 q1}]"));
    EXPECT_EQ(found(), (std::vector<Found>{{{"q2", "q1"}, {RF::BOTH, MM::BOTH, 4 * ns}}}));
    ASSERT_TRUE(f.run("set_output_delay -max -rise 2 -clock clk [get_ports q1]"));
    const std::vector<Found> cases_split{{{"q2"}, {RF::BOTH, MM::BOTH, 4 * ns}},
                                         {{"q1"}, {RF::FALL, MM::BOTH, 4 * ns}},
                                         {{"q1"}, {RF::RISE, MM::MIN, 4 * ns}},
                                         {{"q1"}, {RF::RISE, MM::MAX, 2 * ns}}};
    EXPECT_EQ(found(), cases_split);
    // -add_delay relative to another clock leaves the list; to the same edge it replaces there.
    ASSERT_TRUE(f.run("set_output_delay 5 -clock clk [get_ports {q1 q2}]"));
    ASSERT_TRUE(f.run("set_output_delay 3 -clock v -add_delay [get_ports q1]"));
    ASSERT_TRUE(f.run("set_output_delay 3.5 -clock clk -clock_fall -add_delay [get_ports q1]"));
    EXPECT_EQ(found().size(), 3u);
    EXPECT_EQ(found()[0].objects, (Names{"q1", "q2"}));
    ASSERT_TRUE(f.run("set_output_delay 2 -clock clk -add_delay [get_ports q1]"));
    ASSERT_EQ(found().size(), 4u);
    EXPECT_EQ(found()[2], (Found{{"q2"}, {RF::BOTH, MM::BOTH, 5 * ns}}));
    // Without -add_delay all of the port's go, and one undo brings them back.
    const auto before = found();
    ASSERT_TRUE(f.run("set_output_delay 6 -clock clk [get_ports q1]"));
    EXPECT_EQ(found(), (std::vector<Found>{{{"q2"}, {RF::BOTH, MM::BOTH, 5 * ns}}, {{"q1"}, {RF::BOTH, MM::BOTH, 6 * ns}}}));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(found().size(), before.size());
    for (const Found &x : before)
        EXPECT_EQ(std::ranges::count(found(), x), 1);

    // Input delays, on ports and pins at once: names stay with their references.
    ASSERT_TRUE(f.run("set_input_delay 1 -clock clk [concat [get_pins u_out/A] [get_ports d] [get_pins u_mid1/u_buf/A]]"));
    ASSERT_TRUE(f.run("set_input_delay 2 -clock clk [get_ports d]"));
    std::vector<le::StaIoDelayData> inputs;
    for (const auto &d : STA_ALL(f, io_delay, io_delays))
        if (!d.output)
            inputs.push_back(d);
    ASSERT_EQ(inputs.size(), 2u);
    EXPECT_EQ(inputs[0].objects, (Names{"u_out/A", "u_mid1/u_buf/A"}));
    EXPECT_EQ(inputs[0].pins.size(), 2u);
    EXPECT_TRUE(inputs[0].ports.empty());
    EXPECT_EQ(inputs[1].objects, Names{"d"});
}

// The same object is found by reference when its name has changed, and by name
// when it was made again. Objects that are gone don't stop a command.
TEST(SdcIo, DelaysOnRenamedAndLostObjects)
{
    using Names = std::vector<std::string>;
    SdcFixture f("pair", "module pair (a, y1, y2);\n  input a;\n  output y1, y2;\n  INV_X1 u1 (.A(a), .Z(y1));\n  INV_X1 u2 (.A(a), .Z(y2));\nendmodule\n");
    auto objects = [&]
    {
        std::vector<Names> out;
        for (const auto &d : STA_ALL(f, io_delay, io_delays))
        {
            EXPECT_EQ(d.objects.size(), d.ports.size() + d.pins.size());
            out.push_back(d.objects);
        }
        return out;
    };
    auto edit = [&](auto change)
    {
        {
            le::ext::WriteView view = f.session.write("edit");
            change(view, view.root().get_port_by_name(f.schematic, "y1"));
        }
        f.netlist = *f.link();
    };
    ASSERT_TRUE(f.run("set_output_delay 1 [get_ports {y1 y2}]"));
    edit([](auto &view, le::PortId y1) { ASSERT_TRUE(view.update_port(y1, {.name = "z1"})); });
    ASSERT_TRUE(f.run("set_output_delay 3 [get_ports z1]"));
    EXPECT_EQ(objects(), (std::vector<Names>{{"y2"}, {"z1"}}));

    // Replaced on one, dropped on the one that's gone.
    ASSERT_TRUE(f.run("set_input_delay 1 [get_pins {u1/A u2/A}]"));
    edit([&](auto &view, le::PortId) { ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "u2"))); });
    ASSERT_TRUE(f.run("set_input_delay 2 [get_pins u1/A]"));
    EXPECT_EQ(objects(), (std::vector<Names>{{"y2"}, {"z1"}, {"u1/A"}}));
    EXPECT_EQ(f.logged("STA-SDC-060"), 1u);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(STA_ALL(f, io_delay, io_delays).size(), 3u);
}

// A netlist read again has new objects of the same names: the old settings on
// them are replaced, and the cases the new ones leave out don't come back.
TEST(SdcIo, SettingsOnObjectsMadeAgain)
{
    using Names = std::vector<std::string>;
    SdcFixture f;
    ASSERT_TRUE(f.run("create_clock -name clk -period 10 [get_ports clk]"));
    ASSERT_TRUE(f.run("set_output_delay 1 -clock clk [get_ports {q1 q2}]"));
    ASSERT_TRUE(f.run("set_output_delay 2 -clock clk -reference_pin [get_pins u_out/A] -add_delay -clock_fall [get_ports q2]"));
    ASSERT_TRUE(f.run("set_load 0.1 [get_ports q1]"));
    ASSERT_TRUE(f.run("set_input_delay 3 -clock clk -reference_pin [get_pins u_out/A] [get_ports d]"));
    {
        le::ext::WriteView view = f.session.write("again");
        const le::Root &root = view.root();
        ASSERT_TRUE(view.delete_instance(root.get_instance_by_name(f.schematic, "u_out")));
        const le::PortData q1 = *root.get_port(root.get_port_by_name(f.schematic, "q1"));
        ASSERT_TRUE(view.delete_port(root.get_port_by_name(f.schematic, "q1")));
        ASSERT_TRUE(view.create_port(q1));
    }
    f.netlist = *f.link();
    ASSERT_TRUE(f.run("set_load -max 0.2 [get_ports q1]"));
    const auto loads = STA_ALL(f, port_load, port_loads);
    ASSERT_EQ(loads.size(), 1u);
    EXPECT_EQ(cases(loads), (std::vector<Case>{{RF::BOTH, MM::MAX, 0.2 * pf}}));
    EXPECT_EQ(f.logged("STA-SDC-060"), 1u);

    ASSERT_TRUE(f.run("set_output_delay 4 -clock clk [get_ports q1]"));
    auto delays = STA_ALL(f, io_delay, io_delays);
    ASSERT_EQ(delays.size(), 4u);
    EXPECT_EQ(std::ranges::count(delays, Names{"q1"}, &le::StaIoDelayData::objects), 1);
    EXPECT_EQ(std::ranges::count(delays, Names{"q2"}, &le::StaIoDelayData::objects), 2);
    EXPECT_EQ(f.logged("STA-SDC-060"), 1u); // replaced, not dropped

    // One relative to a pin that's gone keeps its name, to be reported.
    ASSERT_TRUE(f.run("set_input_delay -max 5 -clock clk [get_ports d]"));
    delays = STA_ALL(f, io_delay, io_delays);
    const auto kept = std::ranges::find_if(delays, [](const auto &d) { return !d.output && d.min_max == MM::MIN; });
    ASSERT_NE(kept, delays.end());
    EXPECT_EQ(kept->reference_object, "u_out/A");
    EXPECT_FALSE(kept->reference_pin.id.valid());
}

// An update that changes references and not names: those named still go.
TEST(SdcIo, DelaysWithoutMatchingNames)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("set_output_delay 1 [get_ports q1]"));
    {
        le::ext::WriteView view = f.session.write("update");
        const auto id = view.root().get_sta_mode_io_delays(f.mode).front();
        const le::PortId q1 = view.root().get_port_by_name(f.schematic, "q1"), q2 = view.root().get_port_by_name(f.schematic, "q2");
        ASSERT_TRUE(view.update_sta_io_delay(id, {.ports = std::vector<le::PortId>{q1, q2}}));
    }
    ASSERT_TRUE(f.run("set_output_delay 2 [get_ports q1]"));
    const auto all = STA_ALL(f, io_delay, io_delays);
    ASSERT_EQ(all.size(), 2u);
    ASSERT_EQ(all[0].ports.size(), 1u);
    EXPECT_NE(all[0].ports[0], all[1].ports[0]);
}

// What is left of a long list is kept in pieces, every object in one of them.
TEST(SdcIo, DelaysOnPartOfALongList)
{
    std::string names;
    for (int i = 0; i < 300; ++i)
        names += std::format("{}y{}", i ? ", " : "", i);
    SdcFixture f("wide", std::format("module wide (a, {0});\n  input a;\n  output {0};\n  INV_X1 u (.A(a), .Z(y0));\nendmodule\n", names));
    ASSERT_TRUE(f.run("set_output_delay 1 [all_outputs]"));
    EXPECT_EQ(STA_ALL(f, io_delay, io_delays).size(), 1u);
    const auto check = [&](std::size_t objects)
    {
        std::map<std::string, double> found;
        const auto all = STA_ALL(f, io_delay, io_delays);
        EXPECT_EQ(all.size(), objects);
        le::ext::ReadView view = f.session.read();
        for (const auto &d : all)
        {
            ASSERT_EQ(d.objects.size(), d.ports.size());
            EXPECT_LE(d.objects.size(), 128u);
            for (std::size_t i = 0; i < d.objects.size(); ++i)
            {
                EXPECT_EQ(view.root().get_port(d.ports[i])->name, d.objects[i]);
                EXPECT_TRUE(found.emplace(d.objects[i], d.value).second) << d.objects[i];
            }
        }
        EXPECT_EQ(found.size(), 300u);
        EXPECT_EQ(std::ranges::count(found, 2 * ns, [](const auto &x) { return x.second; }), static_cast<long>(objects) - 3);
    };
    ASSERT_TRUE(f.run("set_output_delay 2 [get_ports y7]"));
    check(4);
    ASSERT_TRUE(f.run("set_output_delay 2 [get_ports y200]"));
    check(5);
    ASSERT_TRUE(f.session.write().undo());
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(STA_ALL(f, io_delay, io_delays).size(), 1u);
}
