// Liberty LVF and AOCV data (STA-014, plan §5.1.5): sigma and moment tables
// per sigma_type, ocv_derate groups of the library and of cells, the groups
// each cell uses, and ocv_arc_depth.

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
    using sta::liberty::CompiledTable;
    using sta::liberty::TableArgs;
    using K = le::StaTableKind;
    using S = le::StaTableStatistic;

    const std::filesystem::path liberty_dir = std::filesystem::path(STA_TEST_DATA_DIR) / "liberty";
    const std::string ocv_file = (liberty_dir / "sta_tt_0p9v_ocv.lib").string();
    constexpr double um = 1e-6;

    BuildResult build_ocv()
    {
        auto result = sta::liberty::build_file(ocv_file);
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

    const le::StaLibTableData *find(const sta::liberty::ArcBuild &arc, K kind, S statistic,
                                    le::StaSigmaType sigma = le::StaSigmaType::EARLY_AND_LATE)
    {
        for (const le::StaLibTableData &t : arc.tables)
            if (t.kind == kind && t.statistic == statistic && (statistic == S::NOMINAL || t.sigma_type == sigma))
                return &t;
        return nullptr;
    }

    // Every value of `table` is `scale` times the same value of `nominal`
    // (the file rounds to 1e-9 ns).
    void expect_scaled(const le::StaLibTableData *table, const le::StaLibTableData *nominal, double scale)
    {
        ASSERT_TRUE(table);
        ASSERT_TRUE(nominal);
        ASSERT_EQ(table->values.size(), nominal->values.size());
        for (std::size_t i = 0; i < table->values.size(); ++i)
            EXPECT_NEAR(table->values[i], scale * nominal->values[i], 2e-18) << i;
    }

    std::string library(std::string_view body)
    {
        return std::format(R"x(library (t) {{
  time_unit : "1ns";
  capacitive_load_unit (1, pf);
  lu_table_template (d2) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    index_1 ("0.1, 0.2");
    index_2 ("0.01, 0.02");
  }}
  ocv_table_template (depth) {{
    variable_1 : path_depth;
    index_1 ("1, 2");
  }}
  ocv_table_template (depth_distance) {{
    variable_1 : path_depth;
    variable_2 : path_distance;
    index_1 ("1, 2");
    index_2 ("0, 100");
  }}
  ocv_table_template (slew) {{
    variable_1 : input_net_transition;
    index_1 ("0.1, 0.2");
  }}
  {}
}}
)x",
                           body);
    }

    std::string factors(std::string_view templ, std::string_view values, std::string_view rf = "rise_and_fall",
                        std::string_view derate = "late", std::string_view path = "clock_and_data")
    {
        std::string text = std::format("ocv_derate_factors ({}) {{ ", templ);
        if (!rf.empty())
            text += std::format("rf_type : {}; ", rf);
        if (!derate.empty())
            text += std::format("derate_type : {}; ", derate);
        if (!path.empty())
            text += std::format("path_type : {}; ", path);
        return text + std::format("values ({}); }}", values);
    }

    std::string inv(std::string_view timing_extra, std::string_view cell_extra = "")
    {
        return std::format(R"x(cell (INV) {{
    {}
    pin (A) {{ direction : input; capacitance : 0.002; }}
    pin (Z) {{
      direction : output;
      function : "!A";
      timing () {{
        related_pin : "A";
        cell_rise (d2) {{ values ("1, 2", "3, 4"); }}
        {}
      }}
    }}
  }})x",
                           cell_extra, timing_extra);
    }
}

// Sigma tables per sigma_type, on delay, transition and constraint arcs.
TEST(LibertyOcv, SigmaTables)
{
    BuildResult result = build_ocv();
    ASSERT_FALSE(result.libraries.empty());
    const auto &arc = cell(result, "INV_X1").arcs.at(0);
    const auto *cell_rise = find(arc, K::CELL_RISE, S::NOMINAL);
    const auto *cell_fall = find(arc, K::CELL_FALL, S::NOMINAL);
    expect_scaled(find(arc, K::CELL_RISE, S::SIGMA), cell_rise, 0.05);
    expect_scaled(find(arc, K::CELL_FALL, S::SIGMA, le::StaSigmaType::EARLY), cell_fall, 0.04);
    expect_scaled(find(arc, K::CELL_FALL, S::SIGMA, le::StaSigmaType::LATE), cell_fall, 0.06);
    EXPECT_FALSE(find(arc, K::CELL_FALL, S::SIGMA, le::StaSigmaType::EARLY_AND_LATE));
    expect_scaled(find(arc, K::RISE_TRANSITION, S::SIGMA), find(arc, K::RISE_TRANSITION, S::NOMINAL), 0.03);
    EXPECT_FALSE(find(arc, K::CELL_RISE, S::STD_DEV)); // moments only on INV_X2

    const CellBuild &dff = cell(result, "DFF_X1");
    int constraints = 0;
    for (const auto &a : dff.arcs)
        if (a.data.timing_type == le::StaTimingType::SETUP_RISING)
        {
            expect_scaled(find(a, K::RISE_CONSTRAINT, S::SIGMA), find(a, K::RISE_CONSTRAINT, S::NOMINAL), 0.02);
            ++constraints;
        }
    EXPECT_EQ(constraints, 1);

    // Compiled: table() is the nominal one; variation() picks by sigma_type.
    sta::liberty::CompiledArc compiled;
    for (const auto &t : arc.tables)
        compiled.tables.emplace_back(t);
    TableArgs args;
    args.input_transition = 0.1e-9;
    args.output_load = 0.01e-12;
    const double nominal_fall = compiled.table(K::CELL_FALL)->lookup(args);
    EXPECT_EQ(compiled.table(K::CELL_FALL)->statistic(), S::NOMINAL);
    EXPECT_NEAR(compiled.variation(K::CELL_FALL, S::SIGMA, true)->lookup(args), 0.06 * nominal_fall, 2e-18);
    EXPECT_NEAR(compiled.variation(K::CELL_FALL, S::SIGMA, false)->lookup(args), 0.04 * nominal_fall, 2e-18);
    const auto *rise_late = compiled.variation(K::CELL_RISE, S::SIGMA, true);
    ASSERT_TRUE(rise_late);
    EXPECT_EQ(rise_late, compiled.variation(K::CELL_RISE, S::SIGMA, false));
    EXPECT_EQ(rise_late->sigma_type(), le::StaSigmaType::EARLY_AND_LATE);
    EXPECT_FALSE(compiled.variation(K::CELL_RISE, S::MEAN_SHIFT, true));
}

TEST(LibertyOcv, MomentTables)
{
    BuildResult result = build_ocv();
    ASSERT_FALSE(result.libraries.empty());
    const auto &arc = cell(result, "INV_X2").arcs.at(0);
    const auto *nominal = find(arc, K::CELL_RISE, S::NOMINAL);
    expect_scaled(find(arc, K::CELL_RISE, S::MEAN_SHIFT), nominal, 0.01);
    expect_scaled(find(arc, K::CELL_RISE, S::STD_DEV), nominal, 0.05);
    // Skewness is in time units, like the others.
    expect_scaled(find(arc, K::CELL_RISE, S::SKEWNESS), nominal, 0.02);
}

// The groups, the names cells give and ocv_arc_depth at each level.
TEST(LibertyOcv, DerateGroups)
{
    BuildResult result = build_ocv();
    ASSERT_FALSE(result.libraries.empty());
    const auto &lib = result.libraries[0];
    std::vector<std::string> names;
    for (const auto &g : lib.ocv_derates)
        names.push_back(g.data.name);
    EXPECT_EQ(names, (std::vector<std::string>{"aocv_default", "aocv_slow", "lvf_distance"}));
    EXPECT_EQ(lib.data.default_ocv_derate_group, "aocv_default");
    EXPECT_EQ(lib.data.default_ocv_derate_distance_group, "lvf_distance");
    EXPECT_EQ(lib.data.ocv_arc_depth, 1.0);
    const auto &dflt = lib.ocv_derates[0];
    ASSERT_EQ(dflt.tables.size(), 4u);
    const auto &late_data = dflt.tables[0];
    EXPECT_EQ(late_data.kind, K::OCV_DERATE_FACTORS);
    EXPECT_EQ(late_data.rf_type, le::StaOcvRfType::RISE_AND_FALL);
    EXPECT_EQ(late_data.derate_type, le::StaOcvDerateType::LATE);
    EXPECT_EQ(late_data.path_type, le::StaOcvPathType::DATA);
    EXPECT_EQ(late_data.variable_1, le::StaTableVariable::PATH_DEPTH);
    EXPECT_EQ(late_data.variable_2, le::StaTableVariable::PATH_DISTANCE);
    // Distances are SI metres; factors have no unit.
    ASSERT_EQ(late_data.index_2.size(), 3u);
    EXPECT_NEAR(late_data.index_2[2], 1000 * um, 1e-15);
    EXPECT_NEAR(late_data.values[0], 1.1, 1e-12);

    const CellBuild &inv2 = cell(result, "INV_X2");
    EXPECT_EQ(inv2.data.ocv_derate_group, "aocv_local");
    ASSERT_EQ(inv2.ocv_derates.size(), 1u);
    EXPECT_EQ(inv2.ocv_derates[0].data.name, "aocv_local");
    EXPECT_EQ(cell(result, "BUF_X1").data.ocv_derate_group, "aocv_slow");
    EXPECT_EQ(cell(result, "AOI21_X1").data.ocv_arc_depth, 2.0);
    EXPECT_FALSE(cell(result, "INV_X1").data.ocv_arc_depth);
    const CellBuild &mux = cell(result, "MUX2_X1");
    for (const auto &arc : mux.arcs)
    {
        if (mux.pins[arc.from_pin].name == "S")
            EXPECT_EQ(arc.data.ocv_arc_depth, 0.5);
        else
            EXPECT_FALSE(arc.data.ocv_arc_depth);
    }
}

// In a session: the objects and their parents, each cell's resolved groups,
// derate factors (most specific table, clamped) and arc depths.
TEST(LibertyOcv, CreatedAndCompiled)
{
    le::ext::register_all();
    le::Session session;
    le::ext::ExtensionContext ctx(session.handle(), "sta");
    auto engine = sta::engine(ctx);
    BuildResult result = build_ocv();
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
        EXPECT_EQ(root.get_sta_lib_ocv_derate_ids().size(), 4u);
        EXPECT_EQ(root.get_sta_library_ocv_derates(id).size(), 3u);
        for (le::StaLibOcvDerateId g : root.get_sta_library_ocv_derates(id))
            for (le::StaLibTableId t : root.get_sta_lib_ocv_derate_tables(g))
                EXPECT_EQ(root.get_sta_lib_table(t)->ocv_derate, g);

        auto libraries = engine->libraries(root);
        const CompiledLibrary *lib = libraries->library("sta_tt_0p9v_ocv");
        ASSERT_TRUE(lib);
        ASSERT_EQ(lib->ocv_derates().size(), 4u);
        auto group = [&](std::string_view cell_name) { return lib->ocv_derate(lib->cell(cell_name)->ocv_derate); };
        auto distance_group = [&](std::string_view cell_name) { return lib->ocv_derate(lib->cell(cell_name)->ocv_derate_distance); };
        ASSERT_TRUE(group("INV_X1") && group("BUF_X1") && group("INV_X2"));
        EXPECT_EQ(group("INV_X1")->name, "aocv_default");
        EXPECT_EQ(group("BUF_X1")->name, "aocv_slow");
        EXPECT_EQ(group("INV_X2")->name, "aocv_local");
        EXPECT_EQ(distance_group("INV_X2")->name, "lvf_distance");

        // aocv_default: data 2-D, clock 1-D by depth.
        const auto *dflt = group("INV_X1");
        EXPECT_NEAR(*dflt->factor(true, true, false, 2, 100 * um), 1 + 0.1 / 2 + 0.00005 * 100, 1e-9);
        EXPECT_NEAR(*dflt->factor(false, false, false, 4, 1000 * um), 1 - 0.08 / 4 - 0.00004 * 1000, 1e-9);
        EXPECT_NEAR(*dflt->factor(true, true, true, 4, 1000 * um), 1 + 0.05 / 4, 1e-9);
        // Clamped, not extrapolated, past either end.
        EXPECT_NEAR(*dflt->factor(true, true, false, 16, 5000 * um), 1 + 0.1 / 8 + 0.00005 * 1000, 1e-9);
        EXPECT_NEAR(*dflt->factor(true, true, false, 0.5, 0), 1 + 0.1, 1e-9);
        // Between points: linear in depth.
        EXPECT_NEAR(*dflt->factor(true, true, false, 1.5, 0), 1 + (0.1 + 0.05) / 2, 1e-9);

        // aocv_slow: the rise-only scalar beats the rise_and_fall table.
        const auto *slow = group("BUF_X1");
        EXPECT_NEAR(*slow->factor(true, true, false, 3, 0), 1.15, 1e-12);
        EXPECT_NEAR(*slow->factor(false, true, false, 1, 0), 1.2, 1e-9);
        EXPECT_NEAR(*slow->factor(false, false, true, 1, 0), 0.84, 1e-9);
        // aocv_local (INV_X2's own): scalars.
        EXPECT_NEAR(*group("INV_X2")->factor(true, true, false, 7, 0), 1.05, 1e-12);
        EXPECT_NEAR(*group("INV_X2")->factor(false, false, true, 7, 0), 0.95, 1e-12);
        // lvf_distance: by distance only.
        EXPECT_NEAR(*distance_group("INV_X1")->factor(true, true, false, 99, 500 * um), 1 + 0.0002 * 500, 1e-9);

        // ocv_arc_depth: timing group, else cell, else library.
        EXPECT_EQ(lib->cell("INV_X1")->arcs.at(0).ocv_arc_depth, 1.0);
        for (const auto &arc : lib->cell("AOI21_X1")->arcs)
            EXPECT_EQ(arc.ocv_arc_depth, 2.0);
        const auto *mux = lib->cell("MUX2_X1");
        for (const auto &arc : mux->arcs)
            EXPECT_EQ(arc.ocv_arc_depth, mux->pins[arc.from_pin].name == "S" ? 0.5 : 1.0);
    }
    {
        le::ext::WriteView view = session.write("delete");
        ASSERT_TRUE(view.delete_sta_library(id));
    }
    le::ext::ReadView view = session.read();
    EXPECT_TRUE(view.root().get_sta_lib_ocv_derate_ids().empty());
    EXPECT_TRUE(view.root().get_sta_lib_table_ids().empty());
}

// A factor table for one combination is empty when nothing matches.
TEST(LibertyOcv, FactorWithoutMatch)
{
    BuildResult result = sta::liberty::build_text(
        library(std::format("ocv_derate (g) {{ {} }}", factors("depth", "\"1.2, 1.1\"", "rise", "late", "data"))), "t.lib");
    ASSERT_TRUE(result.ok()) << result.errors[0].text;
    sta::liberty::CompiledOcvDerate group{"g", {}};
    for (const auto &t : result.libraries.at(0).ocv_derates.at(0).tables)
        group.tables.emplace_back(t);
    EXPECT_NEAR(*group.factor(true, true, false, 1, 0), 1.2, 1e-12);
    EXPECT_FALSE(group.factor(false, true, false, 1, 0)); // fall
    EXPECT_FALSE(group.factor(true, false, false, 1, 0)); // early
    EXPECT_FALSE(group.factor(true, true, true, 1, 0));   // clock
}

// A later group of the same name replaces the earlier one.
TEST(LibertyOcv, LaterGroupReplaces)
{
    BuildResult result = sta::liberty::build_text(library(std::format("ocv_derate (g) {{ {} }}\n  ocv_derate (g) {{ {} }}",
                                                                      factors("scalar", "\"1.1\""), factors("scalar", "\"1.3\""))),
                                                  "t.lib");
    ASSERT_TRUE(result.ok()) << result.errors[0].text;
    const auto &groups = result.libraries.at(0).ocv_derates;
    ASSERT_EQ(groups.size(), 1u);
    EXPECT_NEAR(groups[0].tables.at(0).values[0], 1.3, 1e-12);
}

// sigma_type on a constraint table is counted and ignored, as the reference
// leaves it out there.
TEST(LibertyOcv, ConstraintSigmaTypeIgnored)
{
    BuildResult result = sta::liberty::build_text(library(R"x(cell (F) {
    pin (D) {
      direction : input;
      timing () {
        related_pin : "CK";
        timing_type : setup_rising;
        rise_constraint (d2) { values ("1, 2", "3, 4"); }
        ocv_sigma_rise_constraint (d2) { sigma_type : late; values ("0.1, 0.2", "0.3, 0.4"); }
      }
    }
    pin (CK) { direction : input; clock : true; }
  })x"),
                                                  "t.lib");
    ASSERT_TRUE(result.ok()) << result.errors[0].text;
    const auto &lib = result.libraries.at(0);
    const auto &names = lib.data.unsupported_attributes;
    EXPECT_NE(std::find(names.begin(), names.end(), "ocv_constraint_table/sigma_type"), names.end());
    const auto &tables = lib.cells.at(0).arcs.at(0).tables;
    ASSERT_EQ(tables.size(), 2u);
    EXPECT_EQ(tables[1].statistic, S::SIGMA);
    EXPECT_EQ(tables[1].sigma_type, le::StaSigmaType::EARLY_AND_LATE);
}

TEST(LibertyOcv, Errors)
{
    struct Case
    {
        std::string body;
        std::string id;
        std::string text;
    };
    const std::vector<Case> cases{
        {std::format("ocv_derate (g) {{ {} }}", factors("depth", "\"1, 1\"", "")), "STA-LIB-012", "needs rf_type, derate_type and path_type"},
        {std::format("ocv_derate (g) {{ {} }}", factors("depth", "\"1, 1\"", "rise", "late", "")), "STA-LIB-012", "needs rf_type"},
        {std::format("ocv_derate (g) {{ {} }}", factors("depth", "\"1, 1\"", "up")), "STA-LIB-012", "rf_type 'up' isn't one of"},
        {std::format("ocv_derate (g) {{ {} }}", factors("depth", "\"1, 1\"", "rise", "worst")), "STA-LIB-012", "derate_type 'worst'"},
        {std::format("ocv_derate (g) {{ {} }}", factors("depth", "\"1, 1\"", "rise", "late", "both")), "STA-LIB-012", "path_type 'both'"},
        {"ocv_derate (g) { }", "STA-LIB-012", "ocv_derate g has no ocv_derate_factors"},
        {std::format("ocv_derate (g) {{ {} }}", factors("slew", "\"1, 1\"")), "STA-LIB-007", "must be indexed by path_depth, path_distance"},
        {std::format("ocv_derate (g) {{ {} }}", factors("depth", "\"1, 1, 1\"")), "STA-LIB-008", "has 3 values"},
        {"default_ocv_derate_group : nope;", "STA-LIB-015", "default_ocv_derate_group nope isn't"},
        {"default_ocv_derate_distance_group : nope;", "STA-LIB-015", "default_ocv_derate_distance_group nope isn't"},
        {std::format("ocv_derate (d) {{ {} }}\n  default_ocv_derate_distance_group : d;", factors("depth", "\"1, 1\"")), "STA-LIB-007",
         "is a distance group"},
        {inv("", "ocv_derate_group : missing;"), "STA-LIB-015", "cell INV's ocv_derate_group missing isn't"},
        {inv("", "ocv_derate_distance_group : missing;"), "STA-LIB-015", "ocv_derate_distance_group missing"},
        {inv(R"x(ocv_sigma_cell_rise (d2) { sigma_type : late; values ("1, 2", "3, 4"); }
        ocv_sigma_cell_rise (d2) { sigma_type : late; values ("1, 2", "3, 4"); })x"),
         "STA-LIB-008", "two SIGMA CELL_RISE tables with sigma_type LATE"},
        {inv(R"x(ocv_sigma_cell_rise (d2) { sigma_type : worst; values ("1, 2", "3, 4"); })x"), "STA-LIB-012",
         "sigma_type 'worst' isn't early, late or early_and_late"},
    };
    for (const Case &c : cases)
    {
        BuildResult result = sta::liberty::build_text(library(c.body), "t.lib");
        ASSERT_FALSE(result.ok()) << c.text;
        EXPECT_EQ(result.errors[0].id, c.id) << c.text << ": " << result.errors[0].text;
        EXPECT_NE(result.errors[0].text.find(c.text), std::string::npos) << result.errors[0].text;
        EXPECT_TRUE(result.errors[0].text.starts_with("t.lib:")) << result.errors[0].text;
    }
    // Early and late tables of one kind, and a cell's own group, are fine.
    BuildResult ok = sta::liberty::build_text(
        library(inv(R"x(ocv_sigma_cell_rise (d2) { sigma_type : early; values ("1, 2", "3, 4"); }
        ocv_sigma_cell_rise (d2) { sigma_type : late; values ("1, 2", "3, 4"); })x",
                    std::format("ocv_derate_group : own;\n    ocv_derate (own) {{ {} }}", factors("scalar", "\"1.1\"")))),
        "t.lib");
    EXPECT_TRUE(ok.ok()) << ok.errors[0].text;
}
