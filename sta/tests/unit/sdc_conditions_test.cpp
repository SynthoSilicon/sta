// SDC operating-condition, wire-load, multi-voltage, power and area commands
// (STA-035, plan §5.4.5): options to fields, replacement, and the names
// checked against the loaded libraries.

#include "sdc_fixture.hpp"

#include <gtest/gtest.h>

namespace
{
    using sta::test::SdcFixture;

    // A second library with wire loads (the synthetic one has none).
    const std::string wire_lib = R"(library (wl_lib) {
  delay_model : table_lookup;
  time_unit : "1ns";
  capacitive_load_unit (1, pf);
  voltage_unit : "1V";
  current_unit : "1mA";
  pulling_resistance_unit : "1kohm";
  operating_conditions (slow) { process : 1; voltage : 0.8; temperature : 125; }
  operating_conditions (fast) { process : 1; voltage : 1.0; temperature : -40; }
  wire_load (small) { resistance : 2; capacitance : 0.1; area : 0.5; slope : 3; fanout_length (1, 1.5); }
  wire_load_selection (by_area) { wire_load_from_area (0, 100, small); }
})";
}

TEST(SdcConditions, OperatingConditions)
{
    SdcFixture f("hier", {}, {wire_lib});
    ASSERT_TRUE(f.run("set_operating_conditions -analysis_type on_chip_variation typical"));
    auto conditions = STA_ALL(f, operating_conditions, operating_conditions);
    ASSERT_EQ(conditions.size(), 1u);
    EXPECT_EQ(conditions[0].condition, "typical");
    EXPECT_EQ(conditions[0].analysis_type, le::StaAnalysisType::ON_CHIP_VARIATION);  // recorded only
    // The design's conditions replace the earlier ones; an instance's are apart.
    ASSERT_TRUE(f.run("set_operating_conditions -max slow -min fast -max_library wl_lib -min_library wl_lib"));
    ASSERT_TRUE(f.run("set_operating_conditions -library sta_tt_0p9v -object_list [get_cells u_out] typical"));
    conditions = STA_ALL(f, operating_conditions, operating_conditions);
    ASSERT_EQ(conditions.size(), 2u);
    EXPECT_EQ(conditions[0].max_condition, "slow");
    EXPECT_EQ(conditions[0].min_library, "wl_lib");
    EXPECT_EQ(conditions[0].analysis_type, le::StaAnalysisType::NONE);
    EXPECT_EQ(conditions[1].cells.size(), 1u);
    EXPECT_EQ(f.error("set_operating_conditions nope"), "STA-SDC-052");
    EXPECT_EQ(f.error("set_operating_conditions -library sta_tt_0p9v slow"), "STA-SDC-052");
    EXPECT_EQ(f.error("set_operating_conditions -library missing typical"), "STA-SDC-052");
    EXPECT_EQ(f.error("set_operating_conditions -max slow typical"), "STA-SDC-053");
    EXPECT_EQ(f.error("set_operating_conditions"), "STA-SDC-053");
    EXPECT_EQ(f.error("set_operating_conditions -analysis_type worst typical"), "STA-SDC-053");
}

TEST(SdcConditions, WireLoad)
{
    SdcFixture f("hier", {}, {wire_lib});
    ASSERT_TRUE(f.run("set_wire_load_model -name small"));
    ASSERT_TRUE(f.run("set_wire_load_model -name small -library wl_lib -min [get_cells u_mid1]"));
    ASSERT_TRUE(f.run("set_wire_load_mode enclosed"));
    ASSERT_TRUE(f.run("set_wire_load_min_block_size 50"));
    ASSERT_TRUE(f.run("set_wire_load_selection_group -max by_area [current_design]"));
    auto settings = STA_ALL(f, wire_load_setting, wire_load_settings);
    ASSERT_EQ(settings.size(), 5u);
    EXPECT_EQ(settings[0].kind, le::StaWireLoadKind::MODEL);
    EXPECT_EQ(settings[0].objects, std::vector<std::string>{"[current_design]"});
    EXPECT_EQ(settings[1].min_max, le::StaMinMax::MIN);
    EXPECT_EQ(settings[1].cells.size(), 1u);
    EXPECT_EQ(settings[2].wire_load_mode, le::StaWireLoadMode::ENCLOSED);
    EXPECT_DOUBLE_EQ(settings[3].block_size, 50.0);
    EXPECT_EQ(settings[4].kind, le::StaWireLoadKind::SELECTION_GROUP);
    EXPECT_EQ(settings[4].objects, std::vector<std::string>{"[current_design]"});
    // A new mode replaces the old; -max on the design's model leaves it min.
    ASSERT_TRUE(f.run("set_wire_load_mode top"));
    ASSERT_TRUE(f.run("set_wire_load_model -name small -max"));
    settings = STA_ALL(f, wire_load_setting, wire_load_settings);
    ASSERT_EQ(settings.size(), 6u);
    EXPECT_EQ(settings[0].min_max, le::StaMinMax::MIN);
    EXPECT_EQ(f.error("set_wire_load_model -name big"), "STA-SDC-052");
    EXPECT_EQ(f.error("set_wire_load_selection_group nope"), "STA-SDC-052");
    EXPECT_EQ(f.error("set_wire_load_mode flat"), "STA-SDC-053");
    EXPECT_EQ(f.error("set_wire_load_min_block_size -1"), "STA-SDC-038");
}

TEST(SdcConditions, VoltagesAndLevelShifters)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("set_voltage 0.81 -min 0.99 -object_list {VDD VDDL}"));
    ASSERT_TRUE(f.run("set_voltage 0.9"));
    ASSERT_TRUE(f.run("set_voltage 0.85 -object_list {VDD VDDL}"));  // replaces the first
    auto voltages = STA_ALL(f, voltage, voltages);
    ASSERT_EQ(voltages.size(), 2u);
    EXPECT_TRUE(voltages[0].supplies.empty());
    EXPECT_DOUBLE_EQ(voltages[1].value, 0.85);
    EXPECT_FALSE(voltages[1].min_value.has_value());

    ASSERT_TRUE(f.run("create_voltage_area -name va1 -coordinate {0 0 10 20} -guard_band_x 1 [get_cells u_mid1]"));
    ASSERT_TRUE(f.run("create_voltage_area -name va1 -coordinate {0 0 30 20} u_mid1"));
    auto areas = STA_ALL(f, voltage_area, voltage_areas);
    ASSERT_EQ(areas.size(), 1u);
    EXPECT_EQ(areas[0].coordinates, (std::vector<double>{0, 0, 30, 20}));
    EXPECT_EQ(areas[0].cells.size(), 1u);
    EXPECT_EQ(f.error("create_voltage_area -name va2 -coordinate {0 0 10} u_mid1"), "STA-SDC-053");
    EXPECT_EQ(f.error("create_voltage_area -coordinate {0 0 1 1} u_mid1"), "STA-SDC-006");

    ASSERT_TRUE(f.run("set_level_shifter_threshold -voltage 0.1"));
    ASSERT_TRUE(f.run("set_level_shifter_strategy -rule low_to_high"));
    auto rules = STA_ALL(f, level_shifter_rule, level_shifter_rules);
    ASSERT_EQ(rules.size(), 1u);  // one per mode
    EXPECT_EQ(rules[0].rule, le::StaLevelShifterRuleKind::LOW_TO_HIGH);
    EXPECT_DOUBLE_EQ(rules[0].threshold_voltage, 0.1);
    EXPECT_DOUBLE_EQ(rules[0].threshold_percent, 0.0);
    EXPECT_EQ(f.error("set_level_shifter_strategy -rule sideways"), "STA-SDC-053");
}

TEST(SdcConditions, PowerAreaPorosity)
{
    SdcFixture f;
    ASSERT_TRUE(f.run("set_max_dynamic_power 2 mW"));
    ASSERT_TRUE(f.run("set_max_leakage_power 5"));  // the mode's power unit, mW
    ASSERT_TRUE(f.run("set_max_area 1000"));
    ASSERT_TRUE(f.run("set_max_dynamic_power 3 uW"));  // replaces the first
    auto limits = STA_ALL(f, design_limit, design_limits);
    ASSERT_EQ(limits.size(), 3u);
    EXPECT_EQ(limits[0].kind, le::StaDesignLimitKind::MAX_LEAKAGE_POWER);
    EXPECT_DOUBLE_EQ(limits[0].value, 5e-3);
    EXPECT_DOUBLE_EQ(limits[1].value, 1000.0);
    EXPECT_DOUBLE_EQ(limits[2].value, 3e-6);
    EXPECT_EQ(f.error("set_max_dynamic_power 1 horsepower"), "STA-SDC-053");
    EXPECT_EQ(f.error("set_max_area -5"), "STA-SDC-038");
    ASSERT_TRUE(f.run("set_min_porosity 10 u_mid1"));
    EXPECT_EQ(f.logged("STA-SDC-054"), 1u);
}
