// Voltage models (STA-134, plan §5.11.6): interpolating between libraries of several
// voltages, the errors of leaving each one out, and the objects that keep them.

#include "delaycalc/voltage_scaling.hpp"
#include <le/liberty.hpp>
#include "model/voltage_model.hpp"
#include "results/voltage_models.hpp"
#include "util/tcl_list.hpp"
#include "voltage_library.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <unistd.h>

using namespace sta;
using delaycalc::VoltageErrors;
using test::text_of;
using test::VoltageLibrary;
using Method = le::StaVoltageMethod;

namespace
{
    // The values halve, roughly, over 0.2 V.
    const VoltageLibrary low{.name = "low", .volts = 0.8, .delay = 100, .slew = 60, .table = 16, .setup = 40, .capacitance = 1.0};
    const VoltageLibrary mid{.name = "mid", .volts = 0.9, .delay = 70, .slew = 45, .table = 12, .setup = 25, .capacitance = 1.25};
    const VoltageLibrary high{.name = "high", .volts = 1.0, .delay = 50, .slew = 30, .table = 9, .setup = 20, .capacitance = 1.4};

    struct Fixture
    {
        le::Session session;
        le::ext::ExtensionContext ctx{session.handle(), "sta"};

        explicit Fixture(const std::vector<VoltageLibrary> &libraries = {low, mid, high})
        {
            le::ext::register_all();
            for (const VoltageLibrary &l : libraries)
                load(text_of(l), l.name + ".lib");
        }
        void load(const std::string &text, const std::string &file)
        {
            le::ext::WriteView view = session.write("libraries");
            std::vector<le::liberty::Result<le::liberty::BuildResult>> builds;
            builds.push_back(le::liberty::build_text(text, file));
            const std::vector<std::string> files{file};
            const auto done = le::liberty::load_libraries(view, std::move(builds), files);
            ASSERT_TRUE(done) << done.error().front().text;
        }
        std::shared_ptr<const le::liberty::CompiledLibraries> libraries() { return engine(ctx)->libraries(session.read().root()); }

        Result<results::AnalysedVoltages> analyze(const std::vector<std::string> &names, const std::vector<std::string> &cells = {})
        {
            std::vector<std::string> args{"-libraries", util::join_tcl_list(names)};
            if (!cells.empty())
                args.insert(args.end(), {"-cells", util::join_tcl_list(cells)});
            return results::analyze_voltage_scaling(ctx, *engine(ctx), args);
        }
        std::vector<le::StaVoltageModelData> models()
        {
            const auto view = session.read();
            std::vector<le::StaVoltageModelData> out;
            for (const auto id : model::voltage_models(view.root()))
                out.push_back(*view.root().get_sta_voltage_model(id));
            return out;
        }
        // The words of a model's command, without its name.
        Result<std::string> set(std::string command)
        {
            for (std::size_t at; (at = command.find("\\\n")) != std::string::npos;)
                command.erase(at, 2);
            auto words = util::split_tcl_list(command);
            if (!words)
                return std::unexpected(words.error());
            words->erase(words->begin());
            return results::set_voltage_model(ctx, *engine(ctx), *words);
        }
    };

    std::string id_of(const auto &result) { return result ? "none" : result.error().id; }

    void expect_equal(const le::StaVoltageModelData &a, const le::StaVoltageModelData &b)
    {
        EXPECT_EQ(a.library_names, b.library_names);
        EXPECT_EQ(a.library_files, b.library_files);
        EXPECT_EQ(a.library_hashes, b.library_hashes);
        EXPECT_EQ(a.rails, b.rails);
        EXPECT_EQ(a.voltage_min, b.voltage_min);
        EXPECT_EQ(a.voltage_max, b.voltage_max);
        EXPECT_EQ(a.max_gap, b.max_gap);
        EXPECT_EQ(a.method, b.method);
        EXPECT_EQ(a.source, b.source);
        EXPECT_EQ(a.run_directory, b.run_directory);
        EXPECT_EQ(a.made_by, b.made_by);
        EXPECT_EQ(a.delay_median, b.delay_median);
        EXPECT_EQ(a.delay_p95, b.delay_p95);
        EXPECT_EQ(a.delay_max, b.delay_max);
        EXPECT_EQ(a.delay_too_high, b.delay_too_high);
        EXPECT_EQ(a.slew_median, b.slew_median);
        EXPECT_EQ(a.slew_p95, b.slew_p95);
        EXPECT_EQ(a.slew_max, b.slew_max);
        EXPECT_EQ(a.slew_too_high, b.slew_too_high);
        EXPECT_EQ(a.constraint_median, b.constraint_median);
        EXPECT_EQ(a.constraint_p95, b.constraint_p95);
        EXPECT_EQ(a.constraint_max, b.constraint_max);
        EXPECT_EQ(a.constraint_too_high, b.constraint_too_high);
        EXPECT_EQ(a.capacitance_median, b.capacitance_median);
        EXPECT_EQ(a.capacitance_p95, b.capacitance_p95);
        EXPECT_EQ(a.capacitance_max, b.capacitance_max);
        EXPECT_EQ(a.capacitance_too_high, b.capacitance_too_high);
        EXPECT_EQ(a.early_margin, b.early_margin);
        EXPECT_EQ(a.late_margin, b.late_margin);
        EXPECT_EQ(a.cells, b.cells);
        EXPECT_EQ(a.points, b.points);
    }
}

TEST(VoltageScaling, Between)
{
    using delaycalc::between;
    EXPECT_DOUBLE_EQ(between(Method::LINEAR, 0.8, 100, 1.0, 50, 0.9), 75);
    EXPECT_NEAR(between(Method::LOG, 0.8, 100, 1.0, 50, 0.9), std::sqrt(100.0 * 50.0), 1e-9);
    EXPECT_DOUBLE_EQ(between(Method::LOG, 0.8, 100, 1.0, 50, 0.8), 100);
    EXPECT_DOUBLE_EQ(between(Method::LOG, 0.8, 100, 1.0, 50, 1.0), 50);
    // A delay may be 0 or less.
    EXPECT_NEAR(between(Method::LOG, 0.8, 10, 1.0, -10, 0.85), 5, 1e-12);
    EXPECT_NEAR(between(Method::LOG, 0.8, 0, 1.0, 10, 0.9), 5, 1e-12);
}

TEST(VoltageScaling, WhichLibraries)
{
    delaycalc::VoltageLibraries set;
    set.volts = {0.8, 0.9, 1.1};
    EXPECT_EQ(set.below(0.8), 0u);
    EXPECT_EQ(set.below(0.85), 0u);
    EXPECT_EQ(set.below(0.9), 1u);
    EXPECT_EQ(set.below(1.1), 1u);
    EXPECT_EQ(set.below(0.79), std::nullopt);
    EXPECT_EQ(set.below(1.11), std::nullopt);
    EXPECT_EQ(set.below(std::numeric_limits<double>::quiet_NaN()), std::nullopt);
    EXPECT_EQ(set.at(0.9004), 1u);
    EXPECT_EQ(set.at(0.902), std::nullopt);
}

TEST(VoltageScaling, StatisticsAndMargins)
{
    // Twenty delays of 100 ps at each of two voltages. By the first method they are off by 1 %
    // to 20 %, too high; by the second 10 times less, too low.
    VoltageErrors errors({0.9, 1.0});
    for (int i = 1; i <= 20; ++i)
    {
        errors.add(VoltageErrors::delay, 0, 100e-12, (100 + i) * 1e-12, (100 - 0.1 * i) * 1e-12);
        errors.add(VoltageErrors::delay, 1, 100e-12, (100 + 2 * i) * 1e-12, 100e-12);
    }
    const auto first = errors.statistics(VoltageErrors::delay, Method::LINEAR, 0);
    ASSERT_TRUE(first);
    EXPECT_EQ(first->count, 20u);
    EXPECT_NEAR(first->median, 0.11, 1e-9); // the eleventh
    EXPECT_NEAR(first->p95, 0.19, 1e-9);
    EXPECT_NEAR(first->max, 0.20, 1e-9);
    EXPECT_DOUBLE_EQ(first->too_high, 1);
    EXPECT_DOUBLE_EQ(errors.statistics(VoltageErrors::delay, Method::LOG)->too_high, 0);
    EXPECT_FALSE(errors.statistics(VoltageErrors::slew, Method::LOG));
    EXPECT_EQ(errors.method(), Method::LOG);
    EXPECT_EQ(errors.count(), 40u);

    // A margin is a part of the interpolated value, and the largest of any voltage.
    EXPECT_NEAR(errors.margins(Method::LINEAR).early, 38.0 / 138.0, 1e-9);
    EXPECT_DOUBLE_EQ(errors.margins(Method::LINEAR).late, 0);
    EXPECT_NEAR(errors.margins(Method::LOG).late, 1.9 / 98.1, 1e-9);
    // A transition time that is off further counts too.
    errors.add(VoltageErrors::slew, 0, 200e-12, 100e-12, 100e-12);
    EXPECT_NEAR(errors.margins(Method::LOG).late, 1, 1e-9);

    // Short delays are compared with 10 ps, and what isn't a number or is 0 F isn't at all.
    VoltageErrors few({0.9});
    few.add(VoltageErrors::delay, 0, 0, 1e-12, -2e-12);
    EXPECT_NEAR(few.statistics(VoltageErrors::delay, Method::LINEAR)->max, 0.1, 1e-9);
    EXPECT_NEAR(few.statistics(VoltageErrors::delay, Method::LOG)->max, 0.2, 1e-9);
    few.add(VoltageErrors::delay, 0, std::numeric_limits<double>::quiet_NaN(), 0, 0);
    few.add(VoltageErrors::delay, 0, 1e-12, 0, std::numeric_limits<double>::infinity());
    few.add(VoltageErrors::capacitance, 0, 0, 1e-15, 1e-15);
    EXPECT_EQ(few.count(), 1u);
}

TEST(VoltageScaling, LeavesEachLibraryOut)
{
    Fixture f;
    const auto done = f.analyze({"high", "low", "mid"}); // in any order
    ASSERT_TRUE(done) << done.error().text;
    const auto models = f.models();
    ASSERT_EQ(models.size(), 1u);
    const le::StaVoltageModelData &m = models[0];
    EXPECT_EQ(m.library_names, (std::vector<std::string>{"low", "mid", "high"}));
    EXPECT_EQ(m.library_files, (std::vector<std::string>{"low.lib", "mid.lib", "high.lib"}));
    EXPECT_EQ(m.rails, (std::vector<std::string>{"VDD", "VPW"})) << "VIO and VSS stay as they are";
    EXPECT_DOUBLE_EQ(m.voltage_min, 0.8);
    EXPECT_DOUBLE_EQ(m.voltage_max, 1.0);
    EXPECT_NEAR(m.max_gap, 0.2, 1e-12);
    EXPECT_EQ(m.method, Method::LOG);
    EXPECT_EQ(m.source, le::StaVoltageModelSource::LEAVE_ONE_OUT);
    EXPECT_EQ(m.made_by, "sta_analyze_voltage_scaling -libraries {low mid high}");
    EXPECT_EQ(m.cells, 2);

    // Four points are 12, 24, 36 and 48 ps and should be sqrt(16 * 9) = 12 and so on; the
    // other three are 70 ps, from sqrt(100 * 50).
    const double off = (std::sqrt(5000.0) - 70) / 70;
    EXPECT_NEAR(m.delay_max, off, 1e-9);
    EXPECT_NEAR(m.delay_p95, off, 1e-9);
    EXPECT_NEAR(m.delay_median, 0, 1e-9);
    // Transition times: sqrt(60 * 30) = 42.43 for 45.
    const double low_by = 45 - std::sqrt(1800.0);
    EXPECT_NEAR(m.slew_median, low_by / 45, 1e-9);
    EXPECT_DOUBLE_EQ(m.slew_too_high, 0);
    // Constraints and capacitances along a line: 30 ps for 25, 1.2 fF for 1.25.
    EXPECT_NEAR(m.constraint_p95.value(), 5e-12, 1e-18);
    EXPECT_NEAR(m.capacitance_median.value(), 0.05 / 1.25, 1e-9);
    EXPECT_EQ(m.points, 7 + 4 + 2 + 2);
    EXPECT_NEAR(m.early_margin, 1 - 70 / std::sqrt(5000.0), 1e-9);
    EXPECT_NEAR(m.late_margin, low_by / std::sqrt(1800.0), 1e-9);
    EXPECT_TRUE(done->text.contains("0.9 V")) << done->text;
    EXPECT_TRUE(done->text.contains("0.8 and 1 V")) << done->text;
    EXPECT_TRUE(done->text.contains("Interpolation is logarithmic")) << done->text;

    // Again, for one cell: in place of the first. One undo step each.
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}, {"I*"}));
    ASSERT_EQ(f.models().size(), 1u);
    EXPECT_EQ(f.models()[0].made_by, "sta_analyze_voltage_scaling -libraries {low mid high} -cells I*");
    EXPECT_EQ(f.models()[0].constraint_median, std::nullopt);
    ASSERT_TRUE(f.session.write().undo());
    ASSERT_EQ(f.models().size(), 1u);
    expect_equal(f.models()[0], m);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_TRUE(f.models().empty());
}

TEST(VoltageScaling, LibrariesThatDoNotFit)
{
    const auto refused = [](const VoltageLibrary &other, const std::string &says)
    {
        Fixture f({low, other, high});
        const auto done = f.analyze({"low", "mid", "high"});
        EXPECT_EQ(id_of(done), "STA-UPF-024");
        EXPECT_TRUE(!done && done.error().text.contains(says)) << (done ? "" : done.error().text);
        EXPECT_TRUE(f.models().empty());
    };
    VoltageLibrary other = mid;
    other.temperature = 125;
    refused(other, "degrees C");
    other = mid;
    other.volts = 0.8;
    refused(other, "the same voltages");
    other = mid;
    other.extra = "  cell (BUF) { }\n";
    refused(other, "cell BUF");
    other = mid;
    other.other_volts = 1.5;
    refused(other, "change apart");

    Fixture f;
    const auto two = f.analyze({"low", "high"});
    EXPECT_EQ(id_of(two), "STA-UPF-024");
    EXPECT_TRUE(!two && two.error().text.contains("sta_run_spice_library_check")) << (two ? "" : two.error().text);
    EXPECT_EQ(id_of(f.analyze({"low", "low", "high"})), "STA-UPF-024") << "one twice is one";
    EXPECT_EQ(id_of(f.analyze({"low"})), "STA-UPF-024");
    EXPECT_EQ(id_of(f.analyze({"low", "none", "high"})), "STA-UPF-024");
    EXPECT_EQ(id_of(f.analyze({"low", "mid", "high"}, {"X*"})), "STA-UPF-024");
    // Cells that a different supply or cell isn't about.
    other = mid;
    other.other_volts = 1.5;
    other.extra = "  cell (BUF) { }\n";
    Fixture g({low, other, high});
    EXPECT_TRUE(g.analyze({"low", "mid", "high"}, {"INV"}));
}

TEST(VoltageScaling, OnlyANominalVoltage)
{
    // Without pg_pins or a voltage_map, as some libraries are.
    const auto bare = [](const VoltageLibrary &l)
    {
        std::string text = text_of(l), out;
        std::size_t start = 0;
        while (start < text.size())
        {
            const std::size_t end = text.find('\n', start);
            const std::string line = text.substr(start, end - start);
            if (!line.contains("voltage_map") && !line.contains("pg_pin"))
                out += line + "\n";
            start = end + 1;
        }
        return out;
    };
    Fixture f(std::vector<VoltageLibrary>{});
    for (const VoltageLibrary &l : {low, mid, high})
        f.load(bare(l), l.name + ".lib");
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}));
    EXPECT_TRUE(f.models()[0].rails.empty());
    EXPECT_DOUBLE_EQ(f.models()[0].voltage_max, 1.0);
}

TEST(VoltageScaling, TablesThatALibraryLacks)
{
    std::string text = text_of(mid);
    text.replace(text.find("rising_edge"), 11, "falling_edge");
    Fixture f({low, high});
    f.load(text, "mid.lib");
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}));
    EXPECT_EQ(f.models()[0].points, 5 + 2 + 2 + 2);
    bool warned = false;
    for (const auto &entry : engine(f.ctx)->messages().counts())
        warned = warned || entry.id == "STA-UPF-025";
    EXPECT_TRUE(warned);
}

TEST(VoltageModels, WrittenAndReadAgain)
{
    Fixture f;
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}));
    const le::StaVoltageModelData made = f.models()[0];
    const std::string file = (std::filesystem::temp_directory_path() / std::format("sta_models_{}.tcl", getpid())).string();
    ASSERT_TRUE(results::write_voltage_models(f.ctx, std::vector<std::string>{file}, "today"));
    std::ifstream in(file);
    std::string text(std::istreambuf_iterator<char>(in), {});
    std::filesystem::remove(file);
    const std::string command = text.substr(text.find("sta_set_voltage_model \\"));
    EXPECT_EQ(command, model::voltage_model_command(made));

    Fixture other;
    ASSERT_TRUE(other.set(command));
    ASSERT_EQ(other.models().size(), 1u);
    expect_equal(other.models()[0], made);
    ASSERT_TRUE(other.set(command)) << "in place of the first";
    EXPECT_EQ(other.models().size(), 1u);

    // One without constraints, names that need quotes, and margins raised by hand.
    le::StaVoltageModelData odd = made;
    odd.library_names = {"a b", "c{d", "$e"};
    odd.library_files = {"/x y/a.lib", "", "[z].lib"};
    odd.rails.clear();
    odd.constraint_median = odd.constraint_p95 = odd.constraint_max = odd.constraint_too_high = std::nullopt;
    odd.source = le::StaVoltageModelSource::SPICE;
    odd.run_directory = "/run/of {it}";
    odd.method = Method::LINEAR;
    odd.early_margin = 0.5;
    ASSERT_TRUE(other.set(model::voltage_model_command(odd)));
    ASSERT_EQ(other.models().size(), 2u) << "of other libraries";
    expect_equal(other.models()[1], odd);

    EXPECT_EQ(id_of(results::write_voltage_models(f.ctx, std::vector<std::string>{"/no/such/directory/x.tcl"}, "")), "STA-RPT-005");
    EXPECT_EQ(id_of(results::write_voltage_models(f.ctx, std::vector<std::string>{file, "-libraries", "none"}, "")), "STA-UPF-026");
    Fixture empty(std::vector<VoltageLibrary>{});
    EXPECT_EQ(id_of(results::write_voltage_models(empty.ctx, std::vector<std::string>{file}, "")), "STA-UPF-026");
}

TEST(VoltageModels, OfLibrariesThatChanged)
{
    Fixture f;
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}));
    const le::StaVoltageModelData made = f.models()[0];
    EXPECT_TRUE(model::check_model_libraries(made, *f.libraries()));

    VoltageLibrary changed = mid;
    changed.delay = 71;
    f.load(text_of(changed), "mid.lib");
    const auto same = model::check_model_libraries(f.models()[0], *f.libraries());
    ASSERT_EQ(id_of(same), "STA-UPF-022");
    EXPECT_TRUE(same.error().text.contains(made.library_hashes[1])) << same.error().text;
    EXPECT_TRUE(same.error().text.contains("sta_analyze_voltage_scaling")) << same.error().text;
    const auto shown = results::show_voltage_models(f.ctx, *engine(f.ctx), {});
    ASSERT_TRUE(shown);
    EXPECT_TRUE(shown->contains("no: [STA-UPF-022]")) << *shown;
    // Nor can it be made from a file.
    EXPECT_EQ(id_of(f.set(model::voltage_model_command(made))), "STA-UPF-022");
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}));
    EXPECT_TRUE(model::check_model_libraries(f.models()[0], *f.libraries()));

    // A library that isn't loaded yet: the model is made, and can't be used.
    Fixture g({low, high});
    ASSERT_TRUE(g.set(model::voltage_model_command(made)));
    EXPECT_EQ(id_of(model::check_model_libraries(g.models()[0], *g.libraries())), "STA-UPF-022");
    EXPECT_TRUE(model::check_model_libraries(g.models()[0], *g.libraries(), false));
    g.load(text_of(mid), "elsewhere.lib");
    EXPECT_TRUE(model::check_model_libraries(g.models()[0], *g.libraries())) << "what it holds counts, not its name";
}

TEST(VoltageModels, SavedWithTheDesign)
{
    const std::string file = (std::filesystem::temp_directory_path() / std::format("sta_models_{}.led", getpid())).string();
    Fixture f;
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}));
    const le::StaVoltageModelData made = f.models()[0];
    ASSERT_TRUE(f.session.write().write_db(file));

    Fixture g({low, high});
    {
        le::ext::WriteView view = g.session.write("read");
        ASSERT_TRUE(view.read_db(file));
    }
    std::filesystem::remove(file);
    ASSERT_EQ(g.models().size(), 1u);
    expect_equal(g.models()[0], made);
    VoltageLibrary changed = mid;
    changed.setup = 26;
    for (const VoltageLibrary &l : {low, changed, high})
        g.load(text_of(l), l.name + ".lib");
    EXPECT_EQ(id_of(model::check_model_libraries(g.models()[0], *g.libraries())), "STA-UPF-022");
    g.load(text_of(mid), "mid.lib");
    EXPECT_TRUE(model::check_model_libraries(g.models()[0], *g.libraries()));
}

TEST(VoltageModels, BadValues)
{
    Fixture f;
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}));
    const le::StaVoltageModelData good = f.models()[0];
    ASSERT_FALSE(model::check_voltage_model(good));
    const auto bad = [&](const char *what, auto change)
    {
        le::StaVoltageModelData d = good;
        change(d);
        const auto wrong = model::check_voltage_model(d);
        EXPECT_TRUE(wrong && wrong->id == "STA-UPF-023") << what;
        EXPECT_EQ(id_of(f.set(model::voltage_model_command(d))), "STA-UPF-023") << what;
        le::ext::WriteView view = f.session.write("bad");
        EXPECT_FALSE(view.create_sta_voltage_model(d)) << what;
        view.fail();
    };
    const double nan = std::numeric_limits<double>::quiet_NaN();
    bad("a hash", [](auto &d) { d.library_hashes[0] = "12"; });
    bad("hashes", [](auto &d) { d.library_hashes.pop_back(); });
    bad("one library", [](auto &d) { d.library_names.resize(1), d.library_hashes.resize(1), d.library_files.resize(1); });
    bad("one twice", [](auto &d) { d.library_names[1] = d.library_names[0]; });
    bad("the range", [](auto &d) { std::swap(d.voltage_min, d.voltage_max); });
    bad("the gap", [](auto &d) { d.max_gap = 0.3; });
    bad("no gap", [](auto &d) { d.max_gap = 0; });
    bad("a margin", [](auto &d) { d.early_margin = 1; });
    bad("a negative margin", [](auto &d) { d.late_margin = -0.01; });
    bad("margins less than the errors", [](auto &d) { d.early_margin = d.late_margin = 0.01; });
    bad("errors not in order", [](auto &d) { d.delay_p95 = d.delay_max * 2; });
    bad("a share", [](auto &d) { d.slew_too_high = 1.5; });
    bad("no directory", [](auto &d) { d.source = le::StaVoltageModelSource::SPICE; });
    bad("a directory", [](auto &d) { d.run_directory = "/x"; });
    bad("no command", [](auto &d) { d.made_by.clear(); });
    bad("no cells", [](auto &d) { d.cells = 0; });
    bad("no values", [](auto &d) { d.points = 0; });
    {
        le::StaVoltageModelData d = good;
        d.early_margin = nan;
        EXPECT_TRUE(model::check_voltage_model(d));
        d = good;
        d.constraint_p95 = std::nullopt;
        EXPECT_TRUE(model::check_voltage_model(d)) << "only some of a quantity's";
        d = good;
        d.voltage_max = std::numeric_limits<double>::infinity();
        EXPECT_TRUE(model::check_voltage_model(d));
    }

    // Words.
    const std::string command = model::voltage_model_command(good);
    const auto with = [&](const std::string &from, const std::string &to)
    {
        std::string text = command;
        const std::size_t at = text.find(from);
        EXPECT_NE(at, std::string::npos) << from;
        return f.set(text.replace(at, from.size(), to));
    };
    EXPECT_EQ(id_of(with("-method log", "-method cubic")), "STA-UPF-023");
    EXPECT_EQ(id_of(with("-source leave_one_out", "-source guess")), "STA-UPF-023");
    EXPECT_EQ(id_of(with("{delay {", "{delays {")), "STA-UPF-023");
    EXPECT_EQ(id_of(with("{delay {", "{slew {0 0 0 0} delay {")), "STA-UPF-023");
    EXPECT_EQ(id_of(with("{delay {", "{delay {x ")), "STA-UPF-023");
    EXPECT_EQ(id_of(with("-range {0.8", "-range {low")), "STA-UPF-023");
    EXPECT_EQ(id_of(with("-cells 2", "-cells 20000000000")), "STA-UPF-023");
    EXPECT_EQ(id_of(with("-rails", "-rail_names")), "STA-SDC-002");
    EXPECT_EQ(id_of(with("-method log", "")), "STA-SDC-006");

    ASSERT_EQ(f.models().size(), 1u);
    expect_equal(f.models()[0], good);
}

TEST(VoltageModels, OnlyMarginsCanBeRaised)
{
    Fixture f;
    ASSERT_TRUE(f.analyze({"low", "mid", "high"}));
    const le::StaVoltageModelId id = model::voltage_models(f.session.read().root()).front();
    const le::StaVoltageModelData made = f.models()[0];
    const auto update = [&](const le::StaVoltageModelChanges &changes)
    {
        le::ext::WriteView view = f.session.write("update");
        const auto done = view.update_sta_voltage_model(id, changes);
        if (!done)
            view.fail();
        return done.has_value();
    };
    EXPECT_TRUE(update({.early_margin = 0.2}));
    EXPECT_FALSE(update({.early_margin = 0.19})) << "what the user raised stays too";
    EXPECT_FALSE(update({.late_margin = made.late_margin / 2}));
    EXPECT_FALSE(update({.late_margin = 1.0}));
    EXPECT_FALSE(update({.voltage_max = 1.2}));
    EXPECT_FALSE(update({.max_gap = 0.4}));
    EXPECT_FALSE(update({.library_hashes = std::vector<std::string>(3, std::string(64, 'a'))}));
    EXPECT_FALSE(update({.clear_constraint_max = true}));
    EXPECT_TRUE(update({.late_margin = 0.3}));
    EXPECT_DOUBLE_EQ(f.models()[0].early_margin, 0.2);
    EXPECT_DOUBLE_EQ(f.models()[0].late_margin, 0.3);
    EXPECT_DOUBLE_EQ(f.models()[0].voltage_max, 1.0);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_DOUBLE_EQ(f.models()[0].late_margin, made.late_margin);
}
