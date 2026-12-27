// Analysis options (STA-006, plan §5.15 and §4.4): StaAnalysis, its
// defaults, sta_set_option's parsing and checks, undo, saving and the golden
// file of each schema version (which has a SPICE setup too).

#include "engine/engine.hpp"
#include "model/analysis.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <unistd.h>

namespace
{
    using sta::model::find_option;
    using sta::model::options;
    using sta::model::set_option;

    le::ext::ExtensionContext context(le::Session &session) { return le::ext::ExtensionContext(session.handle(), "sta"); }

    std::filesystem::path scratch(const std::string &name)
    {
        return std::filesystem::temp_directory_path() / ("sta_" + std::to_string(::getpid()) + "_" + name);
    }

    // Golden .led files, one per schema version (§4.4).
    const std::filesystem::path golden_dir = std::filesystem::path(STA_TEST_DATA_DIR) / "led";

    // What the golden file holds: options away from their defaults, and a SPICE
    // setup with one child of each class.
    void add_golden_content(le::Session &session)
    {
        le::ext::WriteView view = session.write("golden options");
        ASSERT_TRUE(set_option(view, "crosstalk", "true"));
        ASSERT_TRUE(set_option(view, "statistical_sigmas", "4.5"));
        ASSERT_TRUE(set_option(view, "shared_clock_credit_edges", "either"));
        ASSERT_TRUE(set_option(view, "shared_clock_credit_below", "0.25"));  // ns
        ASSERT_TRUE(set_option(view, "keep_paths_per_group", "7"));

        le::StaSpiceSetupData setup{};
        setup.name = "golden";
        setup.simulator = le::StaSpiceSimulator::XYCE;
        setup.command = "sim %deck";
        setup.cell_netlists = {"cells.spice"};
        setup.step = 2e-12;
        const auto spice = view.create_sta_spice_setup(setup);
        ASSERT_TRUE(spice) << spice.error();
        ASSERT_TRUE(view.create_sta_spice_model({.setup = *spice, .file = "models.lib", .section = "tt"}));

        le::StaVoltageModelData model{};
        model.library_names = {"low", "high"};
        model.library_files = {"low.lib", "high.lib"};
        model.library_hashes = {std::string(64, 'a'), std::string(64, 'b')};
        model.rails = {"VDD"};
        model.voltage_min = 0.72;
        model.voltage_max = 0.9;
        model.max_gap = 0.18;
        model.method = le::StaVoltageMethod::LOG;
        model.source = le::StaVoltageModelSource::SPICE;
        model.run_directory = "/run";
        model.made_by = "sta_run_spice_library_check";
        model.delay_median = model.slew_median = 0.01;
        model.delay_p95 = model.slew_p95 = 0.03;
        model.delay_max = model.slew_max = 0.1;
        model.constraint_median = model.constraint_p95 = model.constraint_max = 5e-12;
        model.constraint_too_high = 0.5;
        model.early_margin = 0.04;
        model.late_margin = 0.02;
        model.cells = 34;
        model.points = 1000;
        const auto made = view.create_sta_voltage_model(model);
        ASSERT_TRUE(made) << made.error();
        le::StaCornerData slow{};
        slow.name = "golden_slow";
        const auto corner = view.create_sta_corner(slow);
        ASSERT_TRUE(corner) << corner.error();
        ASSERT_TRUE(view.create_sta_spice_corner({.setup = *spice, .corner = *corner, .section = "ss", .temperature = {}}));
        ASSERT_TRUE(view.create_sta_spice_supply({.setup = *spice, .supply = "VDD", .node = "vdd"}));
        ASSERT_TRUE(view.create_sta_spice_pin_map({.setup = *spice, .cell = "INV_X1", .pin = "A", .spice_pin = "in"}));
    }

    void expect_golden_content(const le::Root &root, const std::string &where)
    {
        const le::StaAnalysisData data = options(root);
        EXPECT_TRUE(data.crosstalk) << where;
        EXPECT_DOUBLE_EQ(data.statistical_sigmas, 4.5) << where;
        EXPECT_EQ(data.shared_clock_credit_edges, le::StaSharedClockEdges::EITHER) << where;
        EXPECT_DOUBLE_EQ(data.shared_clock_credit_below, 0.25e-9) << where;
        EXPECT_EQ(data.keep_paths_per_group, 7) << where;
        EXPECT_EQ(data.result_retention, 1) << where << ": untouched options keep their defaults";

        const le::StaSpiceSetupId id = root.get_sta_spice_setup_by_name("golden");
        const le::StaSpiceSetupData *setup = root.get_sta_spice_setup(id);
        ASSERT_TRUE(setup) << where;
        EXPECT_EQ(setup->simulator, le::StaSpiceSimulator::XYCE) << where;
        EXPECT_EQ(setup->command, "sim %deck") << where;
        EXPECT_EQ(setup->cell_netlists, std::vector<std::string>{"cells.spice"}) << where;
        EXPECT_DOUBLE_EQ(setup->step, 2e-12) << where;
        ASSERT_EQ(root.get_sta_spice_setup_models(id).size(), 1u) << where;
        EXPECT_EQ(root.get_sta_spice_model(root.get_sta_spice_setup_models(id)[0])->section, "tt") << where;
        ASSERT_EQ(root.get_sta_spice_setup_corners(id).size(), 1u) << where;
        const le::StaSpiceCornerData *corner = root.get_sta_spice_corner(root.get_sta_spice_setup_corners(id)[0]);
        ASSERT_TRUE(root.get_sta_corner(corner->corner)) << where;
        EXPECT_EQ(root.get_sta_corner(corner->corner)->name, "golden_slow") << where;
        EXPECT_EQ(corner->section, "ss") << where;
        ASSERT_EQ(root.get_sta_spice_setup_supplies(id).size(), 1u) << where;
        EXPECT_EQ(root.get_sta_spice_supply(root.get_sta_spice_setup_supplies(id)[0])->node, "vdd") << where;

        std::vector<le::StaVoltageModelData> models;
        root.for_each_sta_voltage_model_id([&](le::StaVoltageModelId model) { models.push_back(*root.get_sta_voltage_model(model)); });
        ASSERT_EQ(models.size(), 1u) << where;
        const le::StaVoltageModelData &model = models.front();
        EXPECT_EQ(model.library_names, (std::vector<std::string>{"low", "high"})) << where;
        EXPECT_EQ(model.library_hashes, (std::vector<std::string>{std::string(64, 'a'), std::string(64, 'b')})) << where;
        EXPECT_EQ(model.rails, std::vector<std::string>{"VDD"}) << where;
        EXPECT_DOUBLE_EQ(model.voltage_min, 0.72) << where;
        EXPECT_EQ(model.method, le::StaVoltageMethod::LOG) << where;
        EXPECT_EQ(model.source, le::StaVoltageModelSource::SPICE) << where;
        EXPECT_EQ(model.constraint_p95, 5e-12) << where;
        EXPECT_EQ(model.capacitance_p95, std::nullopt) << where;
        EXPECT_DOUBLE_EQ(model.early_margin, 0.04) << where;
        EXPECT_EQ(model.points, 1000) << where;
        ASSERT_EQ(root.get_sta_spice_setup_pin_maps(id).size(), 1u) << where;
        EXPECT_EQ(root.get_sta_spice_pin_map(root.get_sta_spice_setup_pin_maps(id)[0])->spice_pin, "in") << where;
    }

    sta::Result<void> set(le::Session &session, std::string_view name, std::string_view value)
    {
        le::ext::WriteView view = session.write("sta_set_option");
        auto result = set_option(view, name, value);
        if (!result)
            view.fail();
        return result;
    }
}

TEST(Analysis, NoObjectUntilAnOptionIsSet)
{
    le::Session session;
    const le::ReadView view = session.read();
    EXPECT_EQ(sta::model::analysis_id(view.root()), std::nullopt);
    const le::StaAnalysisData data = options(view.root());
    EXPECT_EQ(data.name, "sta");
    EXPECT_EQ(data.delay_calc_model, le::StaDelayCalcModel::AUTO);
    EXPECT_TRUE(data.shared_clock_credit);
    EXPECT_DOUBLE_EQ(data.statistical_sigmas, 3.0);
    EXPECT_EQ(data.max_violations, 10000);
}

// The C++ defaults are the schema's: schema_ext.py is read here and each
// option's default compared, so the two can't drift apart.
TEST(Analysis, DefaultsAreTheSchemas)
{
    std::ifstream file(std::filesystem::path(STA_SOURCE_DIR) / "schema_ext.py");
    ASSERT_TRUE(file) << "schema_ext.py";
    std::stringstream text;
    text << file.rdbuf();
    const std::string schema = text.str();

    std::map<std::string, std::string> defaults;
    const std::regex option_line(R"re(o\("(\w+)", "[\w ]+", ([^,]+),)re");
    for (std::sregex_iterator it(schema.begin(), schema.end(), option_line), end; it != end; ++it)
        defaults[(*it)[1]] = (*it)[2];

    const auto table = sta::model::options_table();
    EXPECT_EQ(defaults.size(), table.size()) << "every schema option is in the table, and no other";
    for (const sta::model::Option &option : table)
    {
        const auto found = defaults.find(std::string(option.name));
        ASSERT_NE(found, defaults.end()) << option.name << " isn't in schema_ext.py";
        EXPECT_EQ(found->second, option.schema_default) << option.name;
    }
}

TEST(Analysis, TheFirstSetMakesTheObjectAndUndoRemovesIt)
{
    le::ext::register_all();
    le::Session session;
    ASSERT_TRUE(set(session, "crosstalk", "true"));
    {
        const le::ReadView view = session.read();
        ASSERT_NE(sta::model::analysis_id(view.root()), std::nullopt);
        EXPECT_TRUE(options(view.root()).crosstalk);
    }
    ASSERT_TRUE(set(session, "crosstalk_passes", "4"));
    EXPECT_EQ(options(session.read().root()).crosstalk_passes, 4);

    ASSERT_TRUE(session.write().undo());
    EXPECT_EQ(options(session.read().root()).crosstalk_passes, 2);
    EXPECT_TRUE(options(session.read().root()).crosstalk);
    ASSERT_TRUE(session.write().undo());
    EXPECT_EQ(sta::model::analysis_id(session.read().root()), std::nullopt) << "back to no object: every default";
}

TEST(Analysis, ParsesEachKindOfValue)
{
    le::Session session;
    for (const char *yes : {"true", "1", "yes", "ON", "True"})
    {
        ASSERT_TRUE(set(session, "aocv_enabled", yes)) << yes;
        EXPECT_TRUE(options(session.read().root()).aocv_enabled) << yes;
        ASSERT_TRUE(set(session, "aocv_enabled", "off"));
    }
    ASSERT_TRUE(set(session, "path_recalc", "Worst"));
    EXPECT_EQ(options(session.read().root()).path_recalc, le::StaPathRecalc::WORST);
    ASSERT_TRUE(set(session, "keep_checks", "setup"));
    EXPECT_EQ(options(session.read().root()).keep_checks, le::StaKeptChecks::SETUP);
    ASSERT_TRUE(set(session, "crosstalk_min_share", "0.125"));
    EXPECT_DOUBLE_EQ(options(session.read().root()).crosstalk_min_share, 0.125);
    ASSERT_TRUE(set(session, "clock_lcm_limit", "64"));
    EXPECT_EQ(options(session.read().root()).clock_lcm_limit, 64);
}

TEST(Analysis, TimesAreInTheSessionsUserUnits)
{
    le::Session session;
    ASSERT_TRUE(set(session, "shared_clock_credit_below", "0.1"));
    EXPECT_DOUBLE_EQ(options(session.read().root()).shared_clock_credit_below, 0.1e-9);
    {
        le::ext::WriteView view = session.write();
        le::UserUnits units = view.user_units();
        units.time = 1e-12;
        ASSERT_TRUE(view.set_user_units(units));
    }
    ASSERT_TRUE(set(session, "shared_clock_credit_below", "-20"));
    EXPECT_DOUBLE_EQ(options(session.read().root()).shared_clock_credit_below, -20e-12);
    const sta::model::Option *option = find_option("shared_clock_credit_below");
    EXPECT_EQ(sta::model::format_option_value(*option, options(session.read().root()), 1e-12), "-20");
}

TEST(Analysis, RefusesUnknownOptionsAndBadValues)
{
    le::Session session;
    const auto unknown = set(session, "crosstalks", "true");
    ASSERT_FALSE(unknown);
    EXPECT_EQ(unknown.error().id, "STA-API-004");

    for (const auto &[name, value] : std::vector<std::pair<const char *, const char *>>{
             {"crosstalk", "maybe"},
             {"path_recalc", "fast"},
             {"clock_lcm_limit", "1.5"},
             {"clock_lcm_limit", "0"},
             {"statistical_sigmas", "0"},
             {"statistical_sigmas", "nan"},
             {"crosstalk_min_share", "1.5"},
             {"report_digits", "16"},
             {"inc_full_threshold", ""},
         })
    {
        const auto result = set(session, name, value);
        ASSERT_FALSE(result) << name << " " << value;
        EXPECT_EQ(result.error().id, "STA-API-005") << name << " " << value;
    }
    EXPECT_EQ(sta::model::analysis_id(session.read().root()), std::nullopt) << "a refused first set makes nothing";
}

// The checks guard every edit, not only sta_set_option: update_sta_analysis
// from Tcl or C++ is refused the same way.
TEST(Analysis, ChecksGuardDirectEdits)
{
    le::ext::register_all();
    le::Session session;
    ASSERT_TRUE(set(session, "crosstalk", "true"));
    le::ext::WriteView view = session.write("direct edit");
    const le::StaAnalysisId id = *sta::model::analysis_id(view.root());

    const auto bad = view.update_sta_analysis(id, {.crosstalk_min_share = 2.0});
    ASSERT_FALSE(bad);
    EXPECT_NE(bad.error().find("STA-API-005"), std::string::npos) << bad.error();
    const auto renamed = view.update_sta_analysis(id, {.name = std::string("other")});
    EXPECT_FALSE(renamed);
    EXPECT_TRUE(view.update_sta_analysis(id, {.crosstalk_max_neighbours = 3}));

    le::StaAnalysisData second = sta::model::default_options();
    second.name = "second";
    EXPECT_FALSE(view.create_sta_analysis(second)) << "there is one StaAnalysis";
}

TEST(Analysis, TheListenerSaysOptionsChanged)
{
    le::ext::register_all();
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    const auto engine = sta::engine(ctx);
    engine->changes().take();
    ASSERT_TRUE(set(session, "crosstalk", "true"));
    EXPECT_TRUE(engine->changes().take().options_changed);
    {
        le::WriteView view = session.write("not options");
        view.create_library({.name = "lib"}).value();
    }
    EXPECT_FALSE(engine->changes().take().options_changed);
}

// Plan §4.4: options are saved with the design.
TEST(Analysis, OptionsAreSavedAndReopened)
{
    le::ext::register_all();
    const std::filesystem::path path = scratch("options.led");
    {
        le::Session session;
        add_golden_content(session);
        ASSERT_TRUE(session.write().write_db(path.string()).has_value());
    }
    le::Session reopened;
    {
        le::WriteView view = reopened.write();
        const auto read = view.read_db(path.string());
        ASSERT_TRUE(read.has_value()) << read.error();
    }
    expect_golden_content(reopened.read().root(), "reopened");
    std::filesystem::remove(path);
}

TEST(Analysis, EverySchemaVersionsGoldenFileStillLoads)
{
    ASSERT_TRUE(std::filesystem::exists(golden_dir)) << golden_dir;
    int versions = 0;
    for (const auto &version : std::filesystem::directory_iterator(golden_dir))
    {
        le::Session session;
        const std::filesystem::path file = version.path() / "options.led";
        const auto read = session.write().read_db(file.string());
        ASSERT_TRUE(read.has_value()) << file << ": " << read.error();
        expect_golden_content(session.read().root(), file.string());
        ++versions;
    }
    EXPECT_GE(versions, 1);
}

// Before sta's first release, re-run when a saved class changes; after it,
// once per new VERSION (plan §4.4). Then commit the file:
//   sta_tests --gtest_also_run_disabled_tests --gtest_filter='*WriteGolden*'
TEST(Analysis, DISABLED_WriteGoldenFileForThisSchemaVersion)
{
    constexpr const char *schema_version = "0.1.0"; // schema_ext.py's VERSION
    le::ext::register_all();
    le::Session session;
    add_golden_content(session);
    std::filesystem::create_directories(golden_dir / schema_version);
    ASSERT_TRUE(session.write().write_db((golden_dir / schema_version / "options.led").string()).has_value());
}
