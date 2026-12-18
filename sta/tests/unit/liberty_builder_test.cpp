// The Liberty library model (STA-011, plan §5.1.2): the builder, the StaLib*
// objects it creates, and the engine's compiled libraries.

#include "engine/engine.hpp"
#include "liberty/builder.hpp"
#include "liberty/compiled.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <json.hpp> // nlohmann::json, from the SDK
#include <string>

namespace
{
    using sta::liberty::build_text;
    using sta::liberty::BuildResult;
    using sta::liberty::CompiledLibraries;
    using sta::liberty::TableArgs;

    const std::filesystem::path liberty_dir = std::filesystem::path(STA_TEST_DATA_DIR) / "liberty";

    le::ext::ExtensionContext context(le::Session &session) { return le::ext::ExtensionContext(session.handle(), "sta"); }

    // A library around `body`, in ns and pF, with a 2x2 delay template.
    std::string library(std::string_view body, std::string_view head = "")
    {
        return std::format(R"(library (t) {{
  time_unit : "1ns";
  capacitive_load_unit (1, pf);
  {}
  lu_table_template (d2) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    index_1 ("0.1, 0.2");
    index_2 ("0.01, 0.02");
  }}
  lu_table_template (d2_swapped) {{
    variable_1 : total_output_net_capacitance;
    variable_2 : input_net_transition;
    index_1 ("0.01, 0.02");
    index_2 ("0.1, 0.2");
  }}
  {}
}}
)",
                           head, body);
    }

    BuildResult build(std::string_view text)
    {
        BuildResult result = build_text(text, "t.lib");
        for (const sta::Error &error : result.errors)
            ADD_FAILURE() << error.id << " " << error.text;
        return result;
    }

    std::vector<std::string> error_ids(const BuildResult &result)
    {
        std::vector<std::string> ids;
        for (const sta::Error &error : result.errors)
            ids.push_back(error.id);
        return ids;
    }

    le::StaLibraryId create(le::Session &session, BuildResult result)
    {
        EXPECT_EQ(result.libraries.size(), 1u);
        le::ext::WriteView view = session.write("read library");
        auto id = sta::liberty::create_library(view, std::move(result.libraries.at(0)));
        EXPECT_TRUE(id) << (id ? "" : id.error().text);
        return id ? *id : le::StaLibraryId{};
    }

    le::StaLibCellId cell_id(const le::Root &root, le::StaLibraryId lib, std::string_view name)
    {
        for (le::StaLibCellId id : root.get_sta_library_cells(lib))
            if (root.get_sta_lib_cell(id)->name == name)
                return id;
        return {};
    }

    const le::StaLibPinData *pin(const le::Root &root, le::StaLibCellId cell, std::string_view name)
    {
        for (le::StaLibPinId id : root.get_sta_lib_cell_pins(cell))
            if (root.get_sta_lib_pin(id)->name == name)
                return root.get_sta_lib_pin(id);
        return nullptr;
    }

    std::string lower(std::string text)
    {
        for (char &c : text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }
}

// Every pin capacitance and every delay and transition table of the
// synthetic library reads back in SI: the values as written times the
// library's units, exactly, and the closed forms of the .json within 1e-9.
TEST(LibertyBuilder, SyntheticLibraryRoundTripsIntoSi)
{
    auto built = sta::liberty::build_file((liberty_dir / "sta_tt_0p9v_nldm.lib").string());
    ASSERT_TRUE(built);
    ASSERT_TRUE(built->ok()) << built->errors.front().text;
    le::Session session;
    const le::StaLibraryId lib = create(session, std::move(*built));
    std::ifstream file(liberty_dir / "sta_tt_0p9v_nldm.json");
    const nlohmann::json json = nlohmann::json::parse(file);

    le::ext::ReadView view = session.read();
    const le::Root &root = view.root();
    const le::StaLibraryData *library = root.get_sta_library(lib);
    ASSERT_TRUE(library);
    EXPECT_EQ(library->name, "sta_tt_0p9v");
    EXPECT_EQ(library->time_unit, 1e-9);
    EXPECT_EQ(library->capacitance_unit, 1e-12);
    EXPECT_EQ(library->nom_voltage, 0.9);
    EXPECT_EQ(library->default_max_transition, 0.5 * 1e-9);
    EXPECT_EQ(root.get_sta_library_cells(lib).size(), json["cells"].size());

    // Exactly: INV_X1 Z's cell_rise starts with 0.0272 (ns).
    const le::StaLibCellId inv = cell_id(root, lib, "INV_X1");
    const le::StaLibArcId inv_arc = root.get_sta_lib_cell_arcs(inv).at(0);
    const le::StaLibTableData *first = root.get_sta_lib_table(root.get_sta_lib_arc_tables(inv_arc).at(0));
    EXPECT_EQ(first->kind, le::StaTableKind::CELL_RISE);
    EXPECT_EQ(first->values[0], 0.0272 * 1e-9);
    EXPECT_EQ(first->index_1[0], 0.01 * 1e-9);
    EXPECT_EQ(first->index_2[0], 0.001 * 1e-12);

    const auto kinds = std::map<std::string, le::StaTableKind>{{"cell_rise", le::StaTableKind::CELL_RISE},
                                                               {"cell_fall", le::StaTableKind::CELL_FALL},
                                                               {"rise_transition", le::StaTableKind::RISE_TRANSITION},
                                                               {"fall_transition", le::StaTableKind::FALL_TRANSITION},
                                                               {"rise_constraint", le::StaTableKind::RISE_CONSTRAINT},
                                                               {"fall_constraint", le::StaTableKind::FALL_CONSTRAINT}};
    int checked = 0;
    for (const auto &[cell_name, cell_json] : json["cells"].items())
    {
        const le::StaLibCellId c = cell_id(root, lib, cell_name);
        ASSERT_NE(root.get_sta_lib_cell(c), nullptr) << cell_name;
        for (const auto &[pin_name, pin_json] : cell_json["pins"].items())
        {
            const le::StaLibPinData *p = pin(root, c, pin_name);
            ASSERT_TRUE(p) << cell_name << "/" << pin_name;
            EXPECT_EQ(p->capacitance, pin_json["capacitance"].get<double>() * 1e-12) << cell_name << "/" << pin_name;
            EXPECT_EQ(lower(le::to_string(p->direction)), pin_json["direction"].get<std::string>());
        }
        for (const auto &arc_json : cell_json["arcs"])
        {
            const le::StaLibArcData *arc = nullptr;
            le::StaLibArcId arc_id;
            for (le::StaLibArcId id : root.get_sta_lib_cell_arcs(c))
            {
                const le::StaLibArcData *a = root.get_sta_lib_arc(id);
                const le::StaLibPinData *from = root.get_sta_lib_pin(a->from_pin);
                if (from && from->name == arc_json["from"].get<std::string>() &&
                    root.get_sta_lib_pin(a->to_pin)->name == arc_json["to"].get<std::string>() &&
                    lower(le::to_string(a->timing_type)) == arc_json["timing_type"].get<std::string>())
                    arc = a, arc_id = id;
            }
            ASSERT_TRUE(arc) << cell_name << " " << arc_json.dump();
            for (const auto &[kind_name, kind] : kinds)
            {
                if (!arc_json.contains(kind_name))
                    continue;
                const std::vector<double> k = arc_json[kind_name].get<std::vector<double>>();
                const le::StaLibTableData *table = nullptr;
                for (le::StaLibTableId id : root.get_sta_lib_arc_tables(arc_id))
                    if (root.get_sta_lib_table(id)->kind == kind)
                        table = root.get_sta_lib_table(id);
                ASSERT_TRUE(table) << cell_name << " " << kind_name;
                // value = a + b * index_1 + c * index_2, in ns and pF.
                const std::size_t n2 = table->index_2.size();
                for (std::size_t i = 0; i < table->index_1.size(); ++i)
                    for (std::size_t j = 0; j < n2; ++j)
                    {
                        const double x1 = table->index_1[i] / (table->variable_1 == le::StaTableVariable::TOTAL_OUTPUT_NET_CAPACITANCE ? 1e-12 : 1e-9);
                        const double x2 = table->index_2[j] / (table->variable_2 == le::StaTableVariable::TOTAL_OUTPUT_NET_CAPACITANCE ? 1e-12 : 1e-9);
                        const double expected = (k[0] + k[1] * x1 + k[2] * x2) * 1e-9;
                        EXPECT_NEAR(table->values[i * n2 + j], expected, 1e-9 * 1e-9) << cell_name << " " << kind_name;
                        ++checked;
                    }
            }
        }
    }
    EXPECT_GT(checked, 1000);
}

// Equal arrays are shared: every table of one template shares its indexes.
TEST(LibertyBuilder, EqualArraysAreShared)
{
    BuildResult result = build(library(R"(
  cell (B) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "A";
      timing () { related_pin : "A";
        cell_rise (d2) { values ("1, 2", "3, 4"); }
        cell_fall (d2) { values ("1, 2", "3, 4"); }
      }
    }
  })"));
    const auto &tables = result.libraries.at(0).cells.at(0).arcs.at(0).tables;
    ASSERT_EQ(tables.size(), 2u);
    EXPECT_EQ(&tables[0].values[0], &tables[1].values[0]);
    EXPECT_EQ(&tables[0].index_1[0], &tables[1].index_1[0]);
}

// A template may put the load first: the compiled table looks it up by
// variable, so both orders give the same delay.
TEST(LibertyBuilder, TemplatesWithEitherIndexOrder)
{
    // value = slew + 10 * load (ns, pF), written in both orders.
    BuildResult result = build(library(R"(
  cell (B) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "A";
      timing () { related_pin : "A";
        cell_rise (d2) { values ("0.2, 0.3", "0.3, 0.4"); }
        cell_fall (d2_swapped) { values ("0.2, 0.3", "0.3, 0.4"); }
      }
    }
  })"));
    le::Session session;
    create(session, std::move(result));
    le::ext::ReadView view = session.read();
    auto compiled = CompiledLibraries::compile(view.root(), nullptr, false);
    const auto *b = compiled->library("t")->cell("B");
    ASSERT_TRUE(b);
    const auto &arc = b->arcs.at(0);
    const TableArgs args{.input_transition = 0.15e-9, .output_load = 0.012e-12};
    const double expected = 0.15e-9 + 10 * 0.012e-9;
    EXPECT_NEAR(arc.table(le::StaTableKind::CELL_RISE)->lookup(args), expected, 1e-21);
    // Swapped: rows are loads, columns slews: (0.01, 0.1) = 0.2, (0.01, 0.2) = 0.3, ...
    EXPECT_NEAR(arc.table(le::StaTableKind::CELL_FALL)->lookup(args), expected, 1e-21);
    // Extrapolation past the ends is linear.
    const TableArgs far{.input_transition = 0.4e-9, .output_load = 0.03e-12};
    EXPECT_NEAR(arc.table(le::StaTableKind::CELL_RISE)->lookup(far), 0.4e-9 + 0.3e-9, 1e-21);
}

// A bus becomes one pin per bit plus a StaLibPinGroup; a pin group inside it
// overrides its bits; timing on the bus applies to every bit, related to
// every bit of a related bus. A bundle's members are pins of their own names.
TEST(LibertyBuilder, BusesAndBundlesExpandToPins)
{
    BuildResult result = build(library(R"(
  cell (REG4) {
    pin (CK) { direction : input; clock : true; capacitance : 0.003; }
    bus (D) { bus_type : bus4; direction : input; capacitance : 0.001;
      pin (D[0]) { capacitance : 0.002; }
      timing () { related_pin : "CK"; timing_type : setup_rising;
        rise_constraint (scalar) { values ("0.05"); }
      }
    }
    bus (Q) { bus_type : bus4; direction : output;
      timing () { related_pin : "CK"; timing_type : rising_edge;
        cell_rise (d2) { values ("1, 2", "3, 4"); }
      }
    }
    bundle (S) { members (S1, S2); direction : input; capacitance : 0.004; }
  })",
                                       R"(type (bus4) { base_type : array; data_type : bit; bit_width : 4; bit_from : 3; bit_to : 0; downto : true; })"));
    const auto &cell = result.libraries.at(0).cells.at(0);
    std::map<std::string, const le::StaLibPinData *> pins;
    for (const auto &p : cell.pins)
        pins[p.name] = &p;
    ASSERT_EQ(pins.size(), 1u + 4 + 4 + 2);
    for (int bit = 0; bit < 4; ++bit)
    {
        const auto *d = pins.at(std::format("D[{}]", bit));
        EXPECT_EQ(d->bus, "D");
        EXPECT_EQ(d->bit, bit);
        EXPECT_EQ(d->direction, le::StaPinDirection::INPUT);
        EXPECT_EQ(d->capacitance, (bit == 0 ? 0.002 : 0.001) * 1e-12);
        EXPECT_EQ(pins.at(std::format("Q[{}]", bit))->direction, le::StaPinDirection::OUTPUT);
    }
    EXPECT_EQ(pins.at("S1")->capacitance, 0.004 * 1e-12);
    EXPECT_EQ(pins.at("S2")->bus, "S");
    EXPECT_EQ(pins.at("CK")->bit, -1);
    EXPECT_TRUE(pins.at("CK")->is_clock);
    ASSERT_EQ(cell.pin_groups.size(), 3u);
    EXPECT_EQ(cell.pin_groups[0].name, "D");
    EXPECT_EQ(cell.pin_groups[0].bit_from, 3);
    EXPECT_EQ(cell.pin_groups[0].bit_to, 0);
    EXPECT_EQ(cell.pin_groups[0].members, (std::vector<std::string>{"D[3]", "D[2]", "D[1]", "D[0]"}));
    EXPECT_EQ(cell.pin_groups[2].kind, le::StaPinGroupKind::BUNDLE);
    EXPECT_EQ(cell.pin_groups[2].members, (std::vector<std::string>{"S1", "S2"}));
    // 4 setup arcs (CK -> each D bit) and 4 clock-to-Q arcs.
    ASSERT_EQ(cell.arcs.size(), 8u);
    EXPECT_EQ(cell.arcs[0].data.timing_type, le::StaTimingType::SETUP_RISING);
    EXPECT_EQ(cell.arcs[0].tables.at(0).values[0], 0.05 * 1e-9);
    EXPECT_EQ(cell.arcs[0].tables.at(0).variable_1, le::StaTableVariable::NONE);

    le::Session session;
    const le::StaLibraryId lib = create(session, std::move(result));
    le::ext::ReadView view = session.read();
    EXPECT_EQ(view.root().get_sta_lib_cell_pin_groups(cell_id(view.root(), lib, "REG4")).size(), 3u);
}

// Every timing_type of Liberty is read; one timing group with two related
// pins makes two arcs; min_pulse_width has none.
TEST(LibertyBuilder, EveryTimingType)
{
    std::string timings;
    for (le::StaTimingType type : le::all_sta_timing_type_values)
        timings += std::format(R"(timing () {{ related_pin : "A B"; timing_type : {}; }}
)",
                               lower(le::to_string(type)));
    timings += R"(timing () { timing_type : min_pulse_width; })";
    BuildResult result = build(library(std::format(R"(
  cell (C) {{
    pin (A) {{ direction : input; }}
    pin (B) {{ direction : input; }}
    pin (Z) {{ direction : output; {} }}
  }})",
                                                   timings)));
    const auto &arcs = result.libraries.at(0).cells.at(0).arcs;
    ASSERT_EQ(arcs.size(), 2 * le::all_sta_timing_type_values.size() + 1);
    for (std::size_t i = 0; i < le::all_sta_timing_type_values.size(); ++i)
    {
        EXPECT_EQ(arcs[2 * i].data.timing_type, le::all_sta_timing_type_values[i]);
        EXPECT_EQ(arcs[2 * i].from_pin, 0);
        EXPECT_EQ(arcs[2 * i + 1].from_pin, 1);
        EXPECT_EQ(arcs[2 * i].to_pin, 2);
    }
    EXPECT_EQ(arcs.back().from_pin, -1);
}

// Units other than ns and pF: values are scaled into SI as read.
TEST(LibertyBuilder, UnitsScaleIntoSi)
{
    BuildResult result = build(R"(library (u) {
  time_unit : "1ps";
  capacitive_load_unit (1, ff);
  voltage_unit : "1mV";
  pulling_resistance_unit : "1ohm";
  distance_unit : "1mm";
  nom_voltage : 900;
  default_max_transition : 500;
  default_input_pin_cap : 2;
  lu_table_template (t) { variable_1 : input_net_transition; index_1 ("10, 20"); }
  operating_conditions (oc) { voltage : 810; process : 1; temperature : -40; }
  cell (X) {
    pin (A) { direction : input; }
    pin (Z) { direction : output; max_capacitance : 50; max_transition : 300;
      timing () { related_pin : "A"; cell_rise (t) { values ("30, 40"); } }
    }
  }
})");
    const auto &lib = result.libraries.at(0);
    EXPECT_EQ(lib.data.time_unit, 1e-12);
    EXPECT_EQ(lib.data.capacitance_unit, 1e-15);
    EXPECT_EQ(lib.data.voltage_unit, 1e-3);
    EXPECT_EQ(lib.data.resistance_unit, 1.0);
    EXPECT_EQ(lib.data.distance_unit, 1e-3);
    EXPECT_EQ(lib.data.nom_voltage, 900 * 1e-3);
    EXPECT_EQ(lib.data.default_max_transition, 500 * 1e-12);
    EXPECT_EQ(lib.data.default_input_pin_cap, 2 * 1e-15);
    EXPECT_EQ(lib.operating_conditions.at(0).voltage, 810 * 1e-3);
    EXPECT_EQ(lib.operating_conditions.at(0).temperature, -40);
    const auto &cell = lib.cells.at(0);
    EXPECT_EQ(cell.pins[0].capacitance, 2 * 1e-15) << "the library's default input capacitance";
    EXPECT_EQ(cell.pins[0].rise_capacitance, 2 * 1e-15);
    EXPECT_EQ(cell.pins[1].max_capacitance, 50 * 1e-15);
    EXPECT_EQ(cell.pins[1].max_transition, 300 * 1e-12);
    const auto &table = cell.arcs.at(0).tables.at(0);
    EXPECT_EQ(table.index_1[1], 20 * 1e-12);
    EXPECT_EQ(table.values[1], 40 * 1e-12);
}

// Wire loads, selections and k-factors are stored as read.
TEST(LibertyBuilder, WireLoadsAndKFactors)
{
    BuildResult result = build(library("", R"(
  k_volt_cell_rise : 0.5;
  k_temp_cell_fall : 0.002;
  default_wire_load : small;
  wire_load (small) { resistance : 2; capacitance : 0.1; area : 0.5; slope : 3; fanout_length (1, 1.5); fanout_length (2, 2.5); }
  wire_load_selection (sel) { wire_load_from_area (0, 100, small); wire_load_from_area (100, 1000, small); })"));
    const auto &lib = result.libraries.at(0);
    EXPECT_EQ(lib.data.k_factor_names, (std::vector<std::string>{"k_volt_cell_rise", "k_temp_cell_fall"}));
    EXPECT_EQ(lib.data.k_factor_values, (std::vector<double>{0.5, 0.002}));
    EXPECT_EQ(lib.data.default_wire_load, "small");
    ASSERT_EQ(lib.wire_loads.size(), 1u);
    EXPECT_EQ(lib.wire_loads[0].fanouts, (std::vector<int>{1, 2}));
    EXPECT_EQ(lib.wire_loads[0].lengths, (std::vector<double>{1.5, 2.5}));
    EXPECT_EQ(lib.wire_loads[0].slope, 3);
    ASSERT_EQ(lib.wire_load_selections.size(), 1u);
    EXPECT_EQ(lib.wire_load_selections[0].max_areas, (std::vector<double>{100, 1000}));
}

// What STA doesn't model is counted per parent/name; power groups are dropped.
TEST(LibertyBuilder, UnsupportedAttributesAreCounted)
{
    BuildResult result = build(library(R"(
  cell (X) {
    cell_leakage_power : 1.5;
    leakage_power () { value : 1; }
    test_cell () { pin (A) { direction : input; } }
    pin (A) { direction : input; driver_type : pull_up; internal_power () { rise_power (scalar) { values ("1"); } } }
  }
  cell (Y) { cell_leakage_power : 2; })",
                                       R"(revision : 1.0; power_lut_template (p) { variable_1 : input_transition_time; }
  lu_table_template (routing) { variable_1 : routing_width; index_1 ("1, 2"); })"));
    const auto &lib = result.libraries.at(0).data;
    std::map<std::string, int> counts;
    for (std::size_t i = 0; i < lib.unsupported_attributes.size(); ++i)
        counts[lib.unsupported_attributes[i]] = lib.unsupported_counts[i];
    EXPECT_EQ(counts, (std::map<std::string, int>{{"cell/cell_leakage_power", 2},
                                                  {"cell/test_cell", 1},
                                                  {"library/power_lut_template", 1},
                                                  {"library/revision", 1},
                                                  {"lu_table_template/routing_width", 1},
                                                  {"pin/driver_type", 1}}));
}

TEST(LibertyBuilder, ErrorsNameTheirLine)
{
    auto errors = [](std::string_view body, std::string_view head = "")
    { return error_ids(build_text(library(body, head), "t.lib")); };
    using V = std::vector<std::string>;
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { cell_rise (nope) { values ("1"); } } } })"),
              V{"STA-LIB-007"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { cell_rise (d2) { values ("1, 2"); } } } })"),
              V{"STA-LIB-008"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { cell_rise (d2) { index_1 ("0.2, 0.1"); values ("1, 2", "3, 4"); } } } })"),
              V{"STA-LIB-008"});
    EXPECT_EQ(errors("", R"(voltage_unit : "1parsec";)"), V{"STA-LIB-009"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { related_pin : "Q"; } } })"), V{"STA-LIB-010"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : sideways; } })"), V{"STA-LIB-012"});
    EXPECT_EQ(errors(R"(cell (X) { area : big; })"), V{"STA-LIB-012"});
    const BuildResult bad = build_text(library(R"(cell (X) { area : big; })"), "t.lib");
    EXPECT_TRUE(bad.errors.at(0).text.starts_with("t.lib:")) << bad.errors.at(0).text;
}

TEST(LibertyBuilder, ALibraryLoadsOnce)
{
    le::Session session;
    create(session, build(library("")));
    le::ext::WriteView view = session.write("again");
    auto again = sta::liberty::create_library(view, build(library("")).libraries.at(0));
    ASSERT_FALSE(again);
    EXPECT_EQ(again.error().id, "STA-LIB-011");
}

// Deleting a library deletes everything in it and tells the engine, whose
// compiled libraries no longer have it; an unchanged library's compiled
// form is reused.
TEST(LibertyBuilder, DeletingALibraryDeletesItsChildrenAndDirtiesTheEngine)
{
    le::ext::register_all();
    le::Session session;
    auto ctx = context(session);
    auto engine = sta::engine(ctx);
    const le::StaLibraryId lib = create(session, build(library(R"(
  cell (B) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; timing () { related_pin : "A"; cell_rise (d2) { values ("1, 2", "3, 4"); } } }
  })")));
    EXPECT_TRUE(engine->changes().take().libraries_changed);
    std::shared_ptr<const CompiledLibraries> before;
    {
        le::ext::ReadView view = session.read();
        before = engine->libraries(view.root());
        EXPECT_EQ(engine->libraries(view.root()), before) << "nothing changed: the same compiled libraries";
        EXPECT_EQ(view.root().get_sta_lib_table_ids().size(), 1u);
    }
    ASSERT_EQ(before->libraries().size(), 1u);

    // Another library: the first one's compiled form is kept.
    BuildResult second = build(library(""));
    second.libraries[0].data.name = "t2";
    create(session, std::move(second));
    {
        le::ext::ReadView view = session.read();
        auto after = engine->libraries(view.root());
        ASSERT_EQ(after->libraries().size(), 2u);
        EXPECT_EQ(after->libraries()[0], before->libraries()[0]);
    }

    {
        le::ext::WriteView view = session.write("delete");
        ASSERT_TRUE(view.delete_sta_library(lib));
    }
    EXPECT_TRUE(engine->changes().take().libraries_changed);
    le::ext::ReadView view = session.read();
    const le::Root &root = view.root();
    EXPECT_TRUE(root.get_sta_lib_cell_ids().size() == 0 && root.get_sta_lib_pin_ids().empty() &&
                root.get_sta_lib_arc_ids().empty() && root.get_sta_lib_table_ids().empty());
    auto after = engine->libraries(root);
    ASSERT_EQ(after->libraries().size(), 1u);
    EXPECT_EQ(after->libraries()[0]->name(), "t2");
    // The compiled library deleted from the database is still readable by
    // whoever holds it.
    EXPECT_EQ(before->libraries()[0]->cell("B")->arcs.size(), 1u);
}

// Libraries are never saved: a design written with one loaded holds no STA object.
TEST(LibertyBuilder, LibrariesAreNotSaved)
{
    le::Session session;
    create(session, build(library("")));
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_{}_libs.led", ::getpid());
    {
        le::ext::WriteView view = session.write("save");
        ASSERT_TRUE(view.write_db(path.string()));
    }
    le::Session reopened;
    {
        le::ext::WriteView view = reopened.write("open");
        ASSERT_TRUE(view.read_db(path.string()));
    }
    std::filesystem::remove(path);
    EXPECT_TRUE(reopened.read().root().get_sta_library_ids().empty());
}
