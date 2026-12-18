// Liberty multi-voltage attributes (STA-016, plan §5.1.7): voltage_map, pg_pin
// types, voltages and bias pins, level shifter, isolation, switch, retention
// and always-on cells and pins, and each pin's power and ground rail.

#include "engine/engine.hpp"
#include "liberty/builder.hpp"
#include "liberty/compiled.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace
{
    using sta::liberty::BuildResult;
    using sta::liberty::CellBuild;
    using sta::liberty::CompiledLibrary;
    using T = le::StaPgType;

    const std::filesystem::path liberty_dir = std::filesystem::path(STA_TEST_DATA_DIR) / "liberty";
    const std::string mv_file = (liberty_dir / "sta_tt_0p9v_mv.lib").string();

    BuildResult build_mv()
    {
        auto result = sta::liberty::build_file(mv_file);
        EXPECT_TRUE(result);
        if (!result)
            return {};
        for (const sta::Error &error : result->errors)
            ADD_FAILURE() << error.id << " " << error.text;
        return std::move(*result);
    }

    const CellBuild &cell(const BuildResult &result, std::string_view name)
    {
        for (const CellBuild &c : result.libraries.at(0).cells)
            if (c.data.name == name)
                return c;
        throw std::runtime_error(std::string(name));
    }

    int pin(const CellBuild &c, std::string_view name)
    {
        for (std::size_t i = 0; i < c.pins.size(); ++i)
            if (c.pins[i].name == name)
                return static_cast<int>(i);
        return -1;
    }

    const le::StaLibPgPinData &pg(const CellBuild &c, std::string_view name)
    {
        for (const le::StaLibPgPinData &p : c.pg_pins)
            if (p.name == name)
                return p;
        throw std::runtime_error(std::string(name));
    }

    // The rail (pg_pin name) of pin `name`: power or ground.
    std::string rail(const CellBuild &c, std::string_view name, bool power)
    {
        const int i = pin(c, name);
        const int r = (power ? c.pin_power_pg : c.pin_ground_pg).at(i);
        return r < 0 ? "" : c.pg_pins[r].name;
    }

    std::string library(std::string_view body)
    {
        return std::format(R"x(library (t) {{
  voltage_unit : "1V";
  voltage_map (VDD, 0.9);
  voltage_map (VDDL, 0.7);
  voltage_map (VSS, 0);
  {}
}}
)x",
                           body);
    }

    // A cell X with pg_pins VDD, VSS and VNW (nwell), the extra pg_pin text
    // `pg_extra`, and pin A with `a_extra`.
    std::string cell_x(std::string_view a_extra, std::string_view pg_extra = "", std::string_view cell_extra = "")
    {
        return std::format(R"x(cell (X) {{
    {}
    pg_pin (VDD) {{ voltage_name : VDD; pg_type : primary_power; }}
    pg_pin (VSS) {{ voltage_name : VSS; pg_type : primary_ground; }}
    pg_pin (VNW) {{ voltage_name : VDD; pg_type : nwell; }}
    {}
    pin (A) {{ direction : input; {} }}
  }})x",
                           cell_extra, pg_extra, a_extra);
    }
}

// voltage_map entries, and each pg_pin's type and voltage.
TEST(LibertyMultiVoltage, VoltagesAndPgPins)
{
    BuildResult result = build_mv();
    ASSERT_FALSE(result.libraries.empty());
    const auto &voltages = result.libraries[0].voltages;
    ASSERT_EQ(voltages.size(), 6u);
    EXPECT_EQ(voltages[1].name, "VDDL");
    EXPECT_DOUBLE_EQ(voltages[1].voltage, 0.7);

    const CellBuild &ls = cell(result, "LSLH_MV_X1");
    EXPECT_EQ(pg(ls, "VDDL").pg_type, T::PRIMARY_POWER);
    ASSERT_TRUE(pg(ls, "VDDL").voltage);
    EXPECT_DOUBLE_EQ(*pg(ls, "VDDL").voltage, 0.7);
    EXPECT_DOUBLE_EQ(*pg(ls, "VDD").voltage, 0.9);
    EXPECT_TRUE(pg(ls, "VDD").std_cell_main_rail);
    EXPECT_FALSE(pg(ls, "VDDL").std_cell_main_rail);
    EXPECT_EQ(pg(ls, "VSS").pg_type, T::PRIMARY_GROUND);
    EXPECT_EQ(pg(cell(result, "ISO_MV_X1"), "VDDB").pg_type, T::BACKUP_POWER);

    const CellBuild &header = cell(result, "HEADER_MV_X1");
    const auto &vvdd = pg(header, "VVDD");
    EXPECT_EQ(vvdd.pg_type, T::INTERNAL_POWER);
    EXPECT_EQ(vvdd.direction, le::StaPinDirection::OUTPUT);
    EXPECT_EQ(vvdd.switch_function, "SLEEP");
    EXPECT_EQ(vvdd.pg_function, "VDD");
    EXPECT_EQ(header.data.switch_cell_type, le::StaSwitchCellType::COARSE_GRAIN);
    EXPECT_TRUE(header.pins[pin(header, "SLEEP")].switch_pin);

    const CellBuild &bb = cell(result, "INVBB_MV_X1");
    EXPECT_EQ(pg(bb, "VNW").pg_type, T::NWELL);
    EXPECT_EQ(pg(bb, "VPW").pg_type, T::PWELL);
    EXPECT_EQ(pg(bb, "VDD").related_bias_pins, std::vector<std::string>{"VNW"});
    EXPECT_EQ(bb.pins[pin(bb, "A")].related_bias_pins, (std::vector<std::string>{"VNW", "VPW"}));
}

// Level shifter, isolation, retention and always-on cells and their pins.
TEST(LibertyMultiVoltage, CellsAndPins)
{
    BuildResult result = build_mv();
    ASSERT_FALSE(result.libraries.empty());
    const CellBuild &lh = cell(result, "LSLH_MV_X1");
    EXPECT_TRUE(lh.data.is_level_shifter);
    EXPECT_EQ(lh.data.level_shifter_type, le::StaLevelShifterType::LH);
    ASSERT_EQ(lh.data.input_voltage_range.size(), 2u);
    EXPECT_NEAR(lh.data.input_voltage_range[0], 0.6, 1e-12);
    EXPECT_NEAR(lh.data.output_voltage_range[1], 1.0, 1e-12);
    const auto &a = lh.pins[pin(lh, "A")];
    EXPECT_TRUE(a.level_shifter_data_pin);
    EXPECT_EQ(a.input_signal_level, "VDDL");
    EXPECT_EQ(lh.pins[pin(lh, "Z")].output_signal_level, "VDD");
    EXPECT_EQ(cell(result, "LSHL_MV_X1").data.level_shifter_type, le::StaLevelShifterType::HL);
    const CellBuild &en = cell(result, "LSLHEN_MV_X1");
    EXPECT_TRUE(en.pins[pin(en, "EN")].level_shifter_enable_pin);

    const CellBuild &iso = cell(result, "ISO_MV_X1");
    EXPECT_TRUE(iso.data.is_isolation_cell);
    EXPECT_FALSE(iso.data.is_clock_isolation_cell);
    EXPECT_TRUE(iso.pins[pin(iso, "A")].isolation_cell_data_pin);
    EXPECT_TRUE(iso.pins[pin(iso, "ISO")].isolation_cell_enable_pin);
    const CellBuild &ckiso = cell(result, "CKISO_MV_X1");
    EXPECT_TRUE(ckiso.data.is_clock_isolation_cell);
    EXPECT_TRUE(ckiso.pins[pin(ckiso, "CK")].clock_isolation_cell_clock_pin);

    const CellBuild &rdff = cell(result, "RDFF_MV_X1");
    EXPECT_EQ(rdff.data.retention_cell, "rdff");
    const auto &save = rdff.pins[pin(rdff, "SAVE")];
    EXPECT_EQ(save.retention_pin_class, le::StaRetentionPinClass::SAVE);
    EXPECT_EQ(save.retention_disable_value, 0);
    EXPECT_EQ(rdff.pins[pin(rdff, "RESTORE")].retention_pin_class, le::StaRetentionPinClass::RESTORE);
    EXPECT_EQ(rdff.pins[pin(rdff, "D")].retention_pin_class, le::StaRetentionPinClass::NONE);

    const CellBuild &ao = cell(result, "AOBUF_MV_X1");
    EXPECT_TRUE(ao.data.always_on);
    EXPECT_TRUE(ao.pins[pin(ao, "Z")].always_on);
    EXPECT_FALSE(ao.pins[pin(ao, "A")].always_on);
    // The base library's flags are read too.
    EXPECT_TRUE(cell(result, "LSLH_X1").data.is_level_shifter);
    EXPECT_TRUE(cell(result, "AOBUF_X1").data.always_on);
}

// Each pin's rails: related_power_pin/related_ground_pin, else the cell's only
// primary_power/primary_ground pg_pin.
TEST(LibertyMultiVoltage, Rails)
{
    BuildResult result = build_mv();
    ASSERT_FALSE(result.libraries.empty());
    const CellBuild &lh = cell(result, "LSLH_MV_X1");
    EXPECT_EQ(rail(lh, "A", true), "VDDL");
    EXPECT_EQ(rail(lh, "Z", true), "VDD");
    EXPECT_EQ(rail(lh, "Z", false), "VSS");
    const CellBuild &iso = cell(result, "ISO_MV_X1");
    EXPECT_EQ(rail(iso, "A", true), "VDD");
    EXPECT_EQ(rail(iso, "ISO", true), "VDDB");

    // Without related_power_pin: the only primary_power pg_pin, and none when
    // there are two.
    BuildResult small = sta::liberty::build_text(library(R"x(cell (ONE) {
    pg_pin (VDD) { voltage_name : VDD; pg_type : primary_power; }
    pg_pin (VSS) { voltage_name : VSS; pg_type : primary_ground; }
    pin (A) { direction : input; }
  }
  cell (TWO) {
    pg_pin (VDD) { voltage_name : VDD; pg_type : primary_power; }
    pg_pin (VDDL) { voltage_name : VDDL; pg_type : primary_power; }
    pg_pin (VSS) { voltage_name : VSS; pg_type : primary_ground; }
    pin (A) { direction : input; }
  })x"),
                                                 "t.lib");
    ASSERT_TRUE(small.ok()) << small.errors[0].text;
    EXPECT_EQ(rail(small.libraries[0].cells[0], "A", true), "VDD");
    EXPECT_EQ(rail(small.libraries[0].cells[0], "A", false), "VSS");
    EXPECT_EQ(rail(small.libraries[0].cells[1], "A", true), "");
    EXPECT_EQ(rail(small.libraries[0].cells[1], "A", false), "VSS");
}

// Created in a session (pins reference their pg_pins) and compiled.
TEST(LibertyMultiVoltage, CreatedAndCompiled)
{
    le::ext::register_all();
    le::Session session;
    le::ext::ExtensionContext ctx(session.handle(), "sta");
    auto engine = sta::engine(ctx);
    BuildResult result = build_mv();
    ASSERT_FALSE(result.libraries.empty());
    le::StaLibraryId id;
    {
        le::ext::WriteView view = session.write("read");
        auto created = sta::liberty::create_library(view, std::move(result.libraries[0]));
        ASSERT_TRUE(created) << created.error().text;
        id = *created;
    }
    {
        le::ext::ReadView view = session.read();
        const le::Root &root = view.root();
        EXPECT_EQ(root.get_sta_library_voltages(id).size(), 6u);
        std::size_t with_rails = 0;
        for (le::StaLibPinId p : root.get_sta_lib_pin_ids())
        {
            const le::StaLibPinData *data = root.get_sta_lib_pin(p);
            if (!data->power_pin.valid())
                continue;
            ++with_rails;
            const le::StaLibPgPinData *rail = root.get_sta_lib_pg_pin(data->power_pin);
            ASSERT_TRUE(rail);
            EXPECT_EQ(rail->cell, data->cell);
        }
        EXPECT_EQ(with_rails, root.get_sta_lib_pin_ids().size());

        auto libraries = engine->libraries(root);
        const CompiledLibrary *lib = libraries->library("sta_tt_0p9v_mv");
        ASSERT_TRUE(lib);
        EXPECT_EQ(lib->voltage("VDDL"), 0.7);
        EXPECT_FALSE(lib->voltage("VNONE"));
        const auto *lh = lib->cell("LSLH_MV_X1");
        ASSERT_TRUE(lh);
        EXPECT_TRUE(lh->is_level_shifter);
        EXPECT_EQ(lh->rail_voltage(lh->pins[lh->pin("A")], true), 0.7);
        EXPECT_EQ(lh->rail_voltage(lh->pins[lh->pin("Z")], true), 0.9);
        EXPECT_EQ(lh->rail_voltage(lh->pins[lh->pin("Z")], false), 0.0);
        EXPECT_TRUE(lh->pins[lh->pin("A")].level_shifter_data_pin);
        EXPECT_EQ(lh->pins[lh->pin("A")].input_signal_level, "VDDL");
        EXPECT_TRUE(lib->cell("RDFF_MV_X1")->is_retention_cell);
        EXPECT_EQ(lib->cell("HEADER_MV_X1")->switch_cell_type, le::StaSwitchCellType::COARSE_GRAIN);
        EXPECT_TRUE(lib->cell("CKISO_MV_X1")->is_clock_isolation_cell);
    }
    {
        le::ext::WriteView view = session.write("delete");
        ASSERT_TRUE(view.delete_sta_library(id));
    }
    le::ext::ReadView view = session.read();
    EXPECT_TRUE(view.root().get_sta_lib_voltage_ids().empty());
    EXPECT_TRUE(view.root().get_sta_lib_pg_pin_ids().empty());
}

TEST(LibertyMultiVoltage, Errors)
{
    struct Case
    {
        std::string body;
        std::string id;
        std::string text;
    };
    const std::vector<Case> cases{
        {"voltage_map (VDD, 1.0);", "STA-LIB-012", "voltage_map VDD is given twice"},
        {"voltage_map (VX);", "STA-LIB-012", "voltage_map takes a name and a voltage"},
        {cell_x("", "pg_pin (P) { voltage_name : VDD; pg_type : sideways; }"), "STA-LIB-012", "pg_type 'sideways' isn't one of"},
        {cell_x("", "pg_pin (P) { voltage_name : VNOPE; pg_type : primary_power; }"), "STA-LIB-015",
         "cell X pg_pin P's voltage_name VNOPE isn't in the library's voltage_map"},
        {cell_x("input_signal_level : VNOPE;"), "STA-LIB-015", "pin A's input_signal_level VNOPE isn't in the library's voltage_map"},
        {cell_x("related_power_pin : VDDX;"), "STA-LIB-015", "pin A's related_power_pin VDDX isn't a pg_pin of cell X"},
        {cell_x("related_ground_pin : GND;"), "STA-LIB-015", "pin A's related_ground_pin GND isn't a pg_pin of cell X"},
        {cell_x("related_bias_pin : \"VNW VSS\";"), "STA-LIB-012",
         "pin A's related_bias_pin VSS isn't a pwell, nwell, deeppwell or deepnwell pg_pin"},
        {cell_x("", "pg_pin (P) { voltage_name : VDD; pg_type : primary_power; related_bias_pin : \"VPW\"; }"), "STA-LIB-015",
         "pg_pin P's related_bias_pin VPW isn't a pg_pin of cell X"},
        {cell_x("", "", "level_shifter_type : UP;"), "STA-LIB-012", "level_shifter_type 'UP' isn't LH, HL or HL_LH"},
        {cell_x("", "", "switch_cell_type : big;"), "STA-LIB-012", "switch_cell_type 'big' isn't coarse_grain or fine_grain"},
        {cell_x("", "", "input_voltage_range (0.8);"), "STA-LIB-012", "input_voltage_range takes two numbers"},
        {cell_x("retention_pin (keep, 0);"), "STA-LIB-012", "retention_pin class 'keep' isn't save, restore or save_restore"},
        {cell_x("retention_pin (save, 2);"), "STA-LIB-012", "retention_pin disable value '2' isn't 0 or 1"},
        {cell_x("pg_function : \"VDD & Q\";"), "STA-LIB-015", "names Q"},
        {cell_x("", "pg_pin (V) { voltage_name : VDD; pg_type : internal_power; pg_function : \"VDD & Q\"; }"), "STA-LIB-015", "names Q"},
    };
    for (const Case &c : cases)
    {
        BuildResult result = sta::liberty::build_text(library(c.body), "t.lib");
        ASSERT_FALSE(result.ok()) << c.text;
        EXPECT_EQ(result.errors[0].id, c.id) << c.text << ": " << result.errors[0].text;
        EXPECT_NE(result.errors[0].text.find(c.text), std::string::npos) << result.errors[0].text;
    }
    // pg_function may name pg_pins and pins; a bias pin list of wells is fine.
    BuildResult ok = sta::liberty::build_text(
        library(cell_x("related_bias_pin : \"VNW\"; related_power_pin : VDD;",
                       "pg_pin (V) { voltage_name : VDD; pg_type : internal_power; direction : output; pg_function : \"VDD & A\"; }")),
        "t.lib");
    EXPECT_TRUE(ok.ok()) << ok.errors[0].text;
}
