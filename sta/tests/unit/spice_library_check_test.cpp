// Library cells against SPICE on their own (STA-086, plan §5.16.9): which points of the
// tables, the decks and what they are compared with, the setup and the voltage they are
// simulated at, and the command from the libraries to the objects and the report.

#include "spice_correlation_fixture.hpp"

#include "delaycalc/voltage_scaling.hpp"
#include "model/voltage_model.hpp"
#include "results/voltage_models.hpp"
#include "spice/library_check.hpp"
#include "voltage_library.hpp"

namespace
{
    using sta::spice::TablePoints;
    using Places = std::vector<std::pair<std::size_t, std::size_t>>;
    constexpr const char *library = "sta_tt_0p9v";

    std::string nominal_text() { return file_text(std::filesystem::path(LIBERTY_TEST_DATA_DIR) / "sta_tt_0p9v_nldm.lib"); }

    struct Checked : Correlated
    {
        sta::Result<le::StaCorrelationRunId> check(const Args &cells, const Args &more = {})
        {
            Args args{"-setup", "ours", "-libraries", library, "-dir", (dir / "decks").string(), "-cells", sta::util::join_tcl_list(cells), "-jobs", "4"};
            args.insert(args.end(), more.begin(), more.end());
            return sta::results::run_spice_library_check(ctx, *engine, args);
        }
        // The decks themselves.
        std::vector<NamedDeck> decks_of(const std::string &cell, LibraryDecks wanted = {}, le::StaCornerId at = {}, std::string_view name = library)
        {
            le::ext::ReadView view = session.read();
            const auto libraries = engine->libraries(view.root());
            const auto &lib = **std::ranges::find_if(libraries->libraries(), [&](const auto &l) { return l->name() == name; });
            const auto setup_here = library_setup(view.root(), setup, at, lib);
            EXPECT_TRUE(setup_here) << text_of(setup_here);
            const auto netlists = CellNetlists::read(setup_here->cell_netlists);
            EXPECT_TRUE(netlists) << text_of(netlists);
            wanted.cells.push_back(*sta::util::Pattern::make(cell));
            int next = 1;
            std::vector<NamedDeck> out;
            for (PathDecks &p : library_decks(view.root(), *setup_here, *netlists, lib, wanted, next))
                std::ranges::move(p.decks, std::back_inserter(out));
            EXPECT_EQ(next, static_cast<int>(out.size()) + 1);
            return out;
        }
        void read_library(const std::string &text)
        {
            const std::vector files{(dir / "more.lib").string()};
            std::ofstream(files.front()) << text;
            le::ext::WriteView view = session.write("read");
            const auto done = le::liberty::load_libraries(view, le::liberty::build_files(files), files);
            ASSERT_TRUE(done);
        }
    };
}

TEST(SpiceLibraryCheck, Points)
{
    EXPECT_EQ(table_points(3, 4, TablePoints::corners), (Places{{0, 0}, {0, 3}, {2, 0}, {2, 3}}));
    EXPECT_EQ(table_points(3, 3, TablePoints::diagonal), (Places{{0, 0}, {0, 2}, {1, 1}, {2, 0}, {2, 2}}));
    // The longer index has every place, the shorter one the nearest.
    EXPECT_EQ(table_points(2, 4, TablePoints::diagonal), (Places{{0, 0}, {0, 1}, {0, 3}, {1, 0}, {1, 2}, {1, 3}}));
    EXPECT_EQ(table_points(2, 2, TablePoints::all), (Places{{0, 0}, {0, 1}, {1, 0}, {1, 1}}));
    EXPECT_EQ(table_points(7, 7, TablePoints::all).size(), 49u);
    // A table with one value, and one with one index.
    for (const TablePoints which : {TablePoints::corners, TablePoints::diagonal, TablePoints::all})
        EXPECT_EQ(table_points(1, 1, which), (Places{{0, 0}}));
    EXPECT_EQ(table_points(1, 3, TablePoints::corners), (Places{{0, 0}, {0, 2}}));
    EXPECT_EQ(table_points(3, 1, TablePoints::diagonal), (Places{{0, 0}, {1, 0}, {2, 0}}));
}

// Every value a deck is compared with is the table's at that point.
TEST(SpiceLibraryCheck, ArcsHaveTheTablesValues)
{
    Checked f;
    const auto decks = f.decks_of("INV_X1", {.points = TablePoints::all});
    ASSERT_EQ(decks.size(), 50u) << "5 slews by 5 loads, twice";
    std::set<std::tuple<double, double, bool>> points;
    for (const NamedDeck &d : decks)
    {
        ASSERT_TRUE(d.deck) << why(d.deck);
        EXPECT_EQ(d.deck->type, DeckType::arc);
        ASSERT_TRUE(d.point);
        EXPECT_EQ(d.point->library, library);
        EXPECT_EQ(d.point->cell, "INV_X1");
        EXPECT_FALSE(d.point->related_slew);
        std::size_t compared = 0;
        for (const Quantity &q : d.deck->quantities)
        {
            if (q.kind != Quantity::Kind::delay)
                continue;
            ++compared;
            EXPECT_EQ(q.from_rise, !q.to_rise);
            EXPECT_NEAR(q.value, (q.to_rise ? inv_rise : inv_fall)(d.point->slew, d.point->load), 1e-6 * ns) << d.name;
            points.emplace(d.point->slew, d.point->load, q.to_rise);
        }
        EXPECT_EQ(compared, 1u);
        EXPECT_TRUE(std::ranges::any_of(d.deck->quantities, [](const Quantity &q) { return q.kind == Quantity::Kind::slew; }));
    }
    EXPECT_EQ(points.size(), 50u) << "no point twice";
    EXPECT_EQ(decks.front().name, "INV_X1_1_arc");
    EXPECT_EQ(f.decks_of("INV_X1").size(), 8u) << "the corners";
    EXPECT_EQ(f.decks_of("INV_X1", {.arcs = false}).size(), 0u);
}

// The two transition times of a check aren't exchanged.
TEST(SpiceLibraryCheck, ChecksHaveTheTablesValues)
{
    Checked f;
    const auto decks = f.decks_of("DFF_X1", {.points = TablePoints::all, .arcs = false});
    ASSERT_EQ(decks.size(), 36u) << "setup and hold, rising and falling, 3 by 3";
    std::size_t setups = 0;
    for (const NamedDeck &d : decks)
    {
        ASSERT_TRUE(d.deck) << why(d.deck);
        ASSERT_TRUE(d.deck->constraint && d.point && d.point->related_slew);
        EXPECT_TRUE(d.name.ends_with("_constraint"));
        EXPECT_NEAR(d.point->load, 0.001 * pf, 1e-20) << "the smallest of the output's";
        ASSERT_EQ(d.deck->quantities.size(), 1u);
        const Quantity &q = d.deck->quantities.front();
        const bool is_setup = q.from == "D";
        setups += is_setup;
        EXPECT_EQ(q.to, is_setup ? "CK" : "D");
        EXPECT_TRUE(is_setup ? q.to_rise : q.from_rise) << "the clock's";
        const bool rises = is_setup ? q.from_rise : q.to_rise;
        const double base = (rises ? 0.04 : 0.045) - (is_setup ? 0 : 0.05);
        EXPECT_NEAR(q.value, (base + (rises ? 0.1 : 0.12) * *d.point->related_slew / ns + (rises ? 0.2 : 0.18) * d.point->slew / ns) * ns, 1e-6 * ns) << d.name;
    }
    EXPECT_EQ(setups, 18u);
    EXPECT_EQ(f.decks_of("DFF_X1", {.checks = false}).size(), 8u) << "the clock to the output";
    EXPECT_EQ(f.decks_of("DFF_X1").size(), 24u);
}

TEST(SpiceLibraryCheck, WhatCanNotBeSimulated)
{
    Checked f;
    // A tri-state driver switched off has no delay to measure, and only a rising EN enables
    // it, though a library may have both transitions.
    std::string text = file_text(std::filesystem::path(LIBERTY_TEST_DATA_DIR) / "sta_tt_0p9v_nldm.lib");
    text.replace(text.find("library (sta_tt_0p9v)"), 21, "library (both)");
    const std::size_t enable = text.find("three_state_enable"), sense = text.rfind("positive_unate", enable);
    ASSERT_LT(enable - sense, 100u);
    text.replace(sense, 14, "non_unate");
    f.read_library(text);
    const auto driver = f.decks_of("TBUF_X1", {}, {}, "both");
    EXPECT_EQ(driver.size(), 16u) << "A to Z and EN to Z";
    std::size_t enables = 0;
    for (const NamedDeck &d : driver)
    {
        ASSERT_TRUE(d.deck) << d.name << ": " << why(d.deck);
        for (const Quantity &q : d.deck->quantities)
            if (q.kind == Quantity::Kind::delay && q.from == "EN")
            {
                ++enables;
                EXPECT_TRUE(q.from_rise);
            }
    }
    EXPECT_EQ(enables, 8u);
    // No netlist: once for the cell.
    const auto none = f.decks_of("XOR2_X1");
    ASSERT_EQ(none.size(), 1u);
    ASSERT_FALSE(none.front().deck);
    EXPECT_EQ(none.front().deck.error().id, "STA-SPC-012");
    EXPECT_TRUE(f.decks_of("no such cell").empty());
}

// The library's own voltage and temperature, whatever a corner scales them to.
TEST(SpiceLibraryCheck, SimulatedAtTheLibrarysOwnConditions)
{
    Checked f;
    ASSERT_TRUE(f.session.write("corner").update_sta_corner(f.corner, {.voltage = 0.7, .temperature = 125.0}));
    ASSERT_TRUE(f.session.write("spice").create_sta_spice_corner({.setup = f.setup, .corner = f.corner, .section = "ss", .temperature = 110.0}));
    ASSERT_TRUE(f.session.write("supply").create_sta_supply_voltage({.corner = f.corner, .name = "VDD", .voltage = 0.6}));
    const auto decks = f.decks_of("INV_X1", {}, f.corner);
    ASSERT_FALSE(decks.empty());
    ASSERT_TRUE(decks.front().deck);
    const std::string &text = decks.front().deck->text;
    EXPECT_TRUE(text.contains("v_VDD=0.9\n")) << text;
    EXPECT_TRUE(text.contains(".temp 25\n")) << text;
    EXPECT_TRUE(text.contains("models.lib\" ss") || text.contains("models.lib' ss") || text.contains("models.lib ss")) << text;
}

// Which section of the device models: each thing it depends on.
TEST(SpiceLibraryCheck, ModelSection)
{
    Checked f;
    const auto section = [&](le::StaCornerId corner = {}) -> std::string
    {
        le::ext::ReadView view = f.session.read();
        const auto setup = library_setup(view.root(), f.setup, corner, *f.engine->libraries(view.root())->libraries().front());
        return setup ? setup->models.front().section.value_or("none") : text_of(setup);
    };
    EXPECT_EQ(section(), "tt") << "the model's own";
    ASSERT_TRUE(f.session.write("libraries").update_sta_corner(f.corner, {.library_names = std::vector<std::string>{library}}));
    EXPECT_EQ(section(), "tt");
    ASSERT_TRUE(f.session.write("spice").create_sta_spice_corner({.setup = f.setup, .corner = f.corner, .section = "ss", .temperature = {}}));
    EXPECT_EQ(section(), "ss") << "the corner's with the library";
    const auto other = f.session.write("other").create_sta_corner({.name = "other"});
    ASSERT_TRUE(other);
    const auto spice = f.session.write("spice").create_sta_spice_corner({.setup = f.setup, .corner = *other, .section = "ff", .temperature = {}});
    ASSERT_TRUE(spice);
    EXPECT_EQ(section(), "ss") << "the other has other libraries";
    ASSERT_TRUE(f.session.write("libraries").update_sta_corner(*other, {.late_library_names = std::vector<std::string>{library}}));
    EXPECT_TRUE(section().contains("different sections of the device models")) << section();
    EXPECT_EQ(section(f.corner), "ss");
    EXPECT_EQ(section(*other), "ff");
    ASSERT_TRUE(f.session.write("same").update_sta_spice_corner(*spice, {.section = "ss"}));
    EXPECT_EQ(section(), "ss") << "both the same";
}

TEST(SpiceLibraryCheck, ManifestReadsBack)
{
    Checked f;
    f.pretend();
    ASSERT_TRUE(f.check({"DFF_X1", "XOR2_X1", "AOI*"}, {"-points", "diagonal"}));
    const auto listed = parse_manifest(file_text(f.dir / "decks" / "manifest.tcl"));
    ASSERT_TRUE(listed) << text_of(listed);
    std::vector<NamedDeck> decks;
    for (const char *cell : {"AOI21_X1", "XOR2_X1", "DFF_X1"})
        std::ranges::move(f.decks_of(cell, {.points = TablePoints::diagonal}), std::back_inserter(decks));
    ASSERT_EQ(listed->size(), decks.size());
    for (std::size_t i = 0; i < decks.size(); ++i)
    {
        const ListedDeck &l = (*listed)[i];
        ASSERT_TRUE(l.point);
        EXPECT_EQ(l.point->library, library);
        EXPECT_EQ(l.point->cell, decks[i].point->cell);
        EXPECT_EQ(l.point->when, decks[i].point->when);
        EXPECT_NEAR(l.point->slew, decks[i].point->slew, 1e-17);
        EXPECT_NEAR(l.point->load, decks[i].point->load, 1e-20);
        ASSERT_EQ(l.point->related_slew.has_value(), decks[i].point->related_slew.has_value());
        if (l.point->related_slew)
            EXPECT_NEAR(*l.point->related_slew, *decks[i].point->related_slew, 1e-17);
        EXPECT_EQ(l.error.empty(), decks[i].deck.has_value());
        EXPECT_TRUE(l.scenario.empty() && l.startpoint.empty());
        if (l.search)
            EXPECT_TRUE(std::isnan(l.search->slack_at_none));
    }
}

// A simulator that is 25 % slower than the library, to objects and the report.
TEST(SpiceLibraryCheck, RunAndReport)
{
    Checked f;
    f.constrain();
    f.pretend();
    f.store(); // Paths aren't taken for the cells'.
    (void)f.last_message();
    const auto run = f.check({"INV_X1", "DFF_X1", "XOR2_X1"});
    ASSERT_TRUE(run) << text_of(run);
    const std::string said = f.last_message();
    EXPECT_TRUE(said.contains("32 deck(s) of 3 cell(s)")) << said;
    EXPECT_TRUE(said.contains("STA-SPC-020") && said.contains("cell XOR2_X1 has no .subckt")) << said;
    const auto results = f.results(*run);
    std::size_t margins = 0;
    for (const le::StaCorrelationResultData &x : results)
    {
        ASSERT_TRUE(x.spice_value) << x.deck << " " << x.measure << ": " << x.message;
        EXPECT_EQ(x.library_name, library);
        EXPECT_TRUE(x.deck.starts_with(x.cell_name + "_")) << x.deck;
        EXPECT_TRUE(x.scenario_name.empty());
        EXPECT_FALSE(f.session.read().root().get_sta_path(x.path));
        EXPECT_FALSE(x.slack);
        ASSERT_TRUE(x.input_slew && x.load);
        const bool margin = x.quantity == le::StaCorrelationQuantity::MARGIN;
        margins += margin;
        EXPECT_EQ(x.related_slew.has_value(), margin);
        EXPECT_NEAR(*x.spice_value, 1.25 * *x.sta_value, margin ? 1.1 * ps : 1e-5 * std::abs(*x.sta_value)) << x.deck << " " << x.measure;
    }
    EXPECT_EQ(margins, 16u);

    const auto text = f.show({"-count", "2", "-csv", (f.dir / "all.csv").string()});
    ASSERT_TRUE(text) << text_of(text);
    std::cout << *text;
    EXPECT_TRUE(text->contains("33 decks, library sta_tt_0p9v, times in ns"));
    EXPECT_TRUE(text->contains("Cells: 2"));
    EXPECT_TRUE(text->contains("Where: "));
    EXPECT_TRUE(text->contains("INV_X1 slew 0.5") || text->contains("DFF_X1 slew 0.5")) << "the largest differences are at the largest transition times";
    EXPECT_FALSE(text->contains("scenario"));
    const std::string csv = file_text(f.dir / "all.csv");
    EXPECT_EQ(std::ranges::count(csv, '\n'), static_cast<std::ptrdiff_t>(results.size()) + 1);
    EXPECT_TRUE(csv.contains(",sta_tt_0p9v,INV_X1,,1e-11,,1e-15,,\n")) << csv.substr(0, 1000);
    const auto one = f.show({"-count", "1"});
    ASSERT_TRUE(one);
    EXPECT_TRUE(one->contains("1 more; -count shows more of them"));

    // The files alone give the same.
    const auto again = f.read_again();
    ASSERT_TRUE(again) << text_of(again);
    const auto second = f.results(*again);
    ASSERT_EQ(second.size(), results.size());
    for (std::size_t i = 0; i < second.size(); ++i)
    {
        EXPECT_EQ(second[i].cell_name, results[i].cell_name);
        EXPECT_NEAR(*second[i].input_slew, *results[i].input_slew, 1e-17);
        EXPECT_NEAR(*second[i].spice_value, *results[i].spice_value, 1e-17);
    }
    // As does the general command, and a new check takes the run's place.
    ASSERT_TRUE(f.simulate_all());
    ASSERT_TRUE(f.check({"INV_X1"}, {"-type", "arc"}));
    EXPECT_EQ(f.runs(), 1u);
}

// What the table of cells is sorted by, and libraries told apart.
TEST(SpiceLibraryCheck, CellsInTheReport)
{
    std::vector<ListedDeck> decks;
    std::vector<SpiceResult> results;
    const auto add = [&](const char *lib, const char *cell, std::optional<double> spice)
    {
        ListedDeck &d = decks.emplace_back();
        d.file = std::format("{}_{}_arc.sp", cell, decks.size());
        d.point = LibraryPoint{.library = lib, .cell = cell, .when = "A & !B", .slew = 1e-11, .related_slew = {}, .load = 2e-15};
        results.push_back({.deck = d.file, .quantity = {.kind = Quantity::Kind::delay, .name = "d", .from = "A", .to = "Z", .from_rise = true, .to_rise = false, .value = 1e-10},
                           .value = spice, .slack = {}, .message = spice ? "" : "no edge"});
    };
    add("a", "GOOD", 1.01e-10);
    add("a", "BAD", 2e-10);
    add("a", "BAD", 1e-10);
    add("a", "NONE", std::nullopt);
    std::string text = sta::report::spice_correlation(decks, results, {});
    std::cout << text;
    EXPECT_TRUE(text.contains("Cells: 3"));
    const auto line = [&](const std::string &end)
    {
        const std::size_t at = text.find(end + "\n");
        return at == std::string::npos ? std::string("nothing") : text.substr(text.rfind('\n', at) + 1, at - text.rfind('\n', at) - 1);
    };
    EXPECT_LT(text.find(" BAD\n"), text.find(" GOOD\n")) << "the furthest off first";
    EXPECT_TRUE(line(" BAD").contains("-50.0")) << line(" BAD");
    EXPECT_TRUE(line(" BAD").contains("-25.0")) << line(" BAD");
    EXPECT_TRUE(text.contains("BAD slew 0.01")) << text;
    EXPECT_TRUE(text.contains("when A & !B"));
    // The same name in another library is another cell.
    add("b", "NONE", 1e-10);
    text = sta::report::spice_correlation(decks, results, {});
    EXPECT_TRUE(text.contains("Cells: 4"));
    EXPECT_TRUE(text.contains("a/NONE\n") && text.contains("b/NONE\n")) << text;
}

TEST(SpiceLibraryCheck, Refusals)
{
    Checked f;
    f.pretend();
    const std::string dir = (f.dir / "decks").string();
    const auto check = [&](const Args &args) { return sta::results::run_spice_library_check(f.ctx, *f.engine, args); };
    EXPECT_TRUE(is(check({"-setup", "other", "-libraries", library, "-dir", dir}), "STA-SPC-018", "no SPICE setup is named other"));
    EXPECT_TRUE(is(check({"-setup", "ours", "-libraries", "x", "-dir", dir}), "STA-SPC-018", "no Liberty library is named x"));
    EXPECT_TRUE(is(check({"-setup", "ours", "-libraries", "", "-dir", dir}), "STA-SPC-018", "-libraries is empty"));
    EXPECT_TRUE(is(f.check({"INV_X1"}, {"-corner", "x"}), "STA-SPC-018", "no corner is named x"));
    EXPECT_TRUE(is(f.check({"INV_X1"}, {"-points", "some"}), "STA-RPT-001", "expected corners, diagonal or all"));
    EXPECT_TRUE(is(f.check({"nothing*"}), "STA-SPC-018", "no cell that -cells nothing* names"));
    EXPECT_TRUE(is(f.check({"INV_X1"}, {"-type", "constraint"}), "STA-SPC-018", "has an arc or a check"));
    EXPECT_FALSE(f.check({"INV_X1"}, {"-type", "stage"}));
    EXPECT_FALSE(check({"-setup", "ours", "-libraries", library, "-dir", dir, "-jobs", "0"}));
    EXPECT_FALSE(check({"-setup", "ours", "-libraries", library}));
    EXPECT_FALSE(std::filesystem::exists(dir)) << "nothing was written";
    ASSERT_TRUE(f.session.write("files").update_sta_spice_setup(f.setup, {.cell_netlists = std::vector<std::string>{(f.dir / "gone.sp").string()}}));
    EXPECT_FALSE(f.check({"INV_X1"}));
    EXPECT_FALSE(std::filesystem::exists(dir));
    EXPECT_EQ(f.runs(), 0u);
}

// A library named twice, by token and by name, is checked once.
TEST(SpiceLibraryCheck, Tokens)
{
    Checked f;
    f.pretend();
    std::string token;
    {
        le::ext::ReadView view = f.session.read();
        token = view.format_token(f.engine->libraries(view.root())->libraries().front()->id());
    }
    const auto run = sta::results::run_spice_library_check(
        f.ctx, *f.engine, Args{"-setup", "sta_spice_setup:ours", "-libraries", token + " " + library, "-dir", (f.dir / "decks").string(), "-cells", "INV_X?", "-corner", "sta_corner:default"});
    ASSERT_TRUE(run) << text_of(run);
    std::set<std::string> decks;
    for (const auto &x : f.results(*run))
        decks.insert(x.deck);
    EXPECT_EQ(decks.size(), 16u) << "INV_X1 and INV_X2, not twice";
    EXPECT_TRUE(decks.contains("INV_X1_1_arc.sp") && decks.contains("INV_X2_16_arc.sp"));
}

// --- Between the voltages of two libraries (STA-134, plan §5.11.6).

namespace
{
    // Libraries whose values halve from 0.8 to 1.0 V, and again to 1.2 V.
    struct BetweenVoltages : Checked
    {
        BetweenVoltages()
        {
            read_library(sta::test::at_voltage(nominal_text(), "v08", 0.8, 2));
            read_library(sta::test::at_voltage(nominal_text(), "v10", 1.0, 1));
            read_library(sta::test::at_voltage(nominal_text(), "v12", 1.2, 0.5));
        }
        sta::Result<le::StaCorrelationRunId> between(const std::string &libraries, const std::string &voltages, const Args &more = {})
        {
            Args args{"-setup", "ours", "-libraries", libraries, "-voltages", voltages, "-dir", (dir / "decks").string(), "-jobs", "4"};
            args.insert(args.end(), more.begin(), more.end());
            if (!std::ranges::contains(more, "-cells"))
                args.insert(args.end(), {"-cells", "INV_X1 DFF_X1"});
            return sta::results::run_spice_library_check(ctx, *engine, args);
        }
        std::vector<le::StaVoltageModelData> models()
        {
            le::ext::ReadView view = session.read();
            std::vector<le::StaVoltageModelData> out;
            for (const auto id : sta::model::voltage_models(view.root()))
                out.push_back(*view.root().get_sta_voltage_model(id));
            return out;
        }
        std::string deck(const std::string &name) { return file_text(dir / "decks" / name); }
    };
}

TEST(SpiceVoltages, ValuesBetweenTwoLibraries)
{
    BetweenVoltages f;
    f.pretend({"FACTOR=1"});
    const auto run = f.between("v10 v08", "0.9", {"-points", "all"});
    ASSERT_TRUE(run) << text_of(run);
    EXPECT_TRUE(f.last_message().contains("STA-UPF-027"));
    std::size_t delays = 0, margins = 0;
    for (const auto &x : f.results(*run))
    {
        EXPECT_EQ(x.library_name, "v08");
        EXPECT_EQ(x.library_above, "v10");
        EXPECT_EQ(x.voltage, 0.9);
        ASSERT_TRUE(x.input_slew && x.load);
        if (x.cell_name == "INV_X1" && x.quantity == le::StaCorrelationQuantity::DELAY)
        {
            ++delays;
            const double at_one = (x.to_rf == le::StaRiseFall::RISE ? inv_rise : inv_fall)(*x.input_slew, *x.load);
            EXPECT_NEAR(*x.sta_value, std::numbers::sqrt2 * at_one, 1e-5 * ns) << "by the logarithm";
        }
        if (x.quantity == le::StaCorrelationQuantity::MARGIN && x.from_name == "D" && x.from_rf == le::StaRiseFall::RISE)
        {
            ++margins;
            const double at_one = (0.04 + 0.1 * *x.related_slew / ns + 0.2 * *x.input_slew / ns) * ns;
            EXPECT_NEAR(*x.sta_value, 1.5 * at_one, 1e-5 * ns) << "along a line";
        }
    }
    EXPECT_EQ(delays, 50u);
    EXPECT_EQ(margins, 9u);
    // The decks have the voltage between, whatever library their points are from.
    EXPECT_TRUE(f.deck("INV_X1_1_arc.sp").contains("v_VDD=0.9\n")) << f.deck("INV_X1_1_arc.sp");

    const auto models = f.models();
    ASSERT_EQ(models.size(), 1u);
    const le::StaVoltageModelData &m = models.front();
    EXPECT_EQ(m.library_names, (std::vector<std::string>{"v08", "v10"}));
    EXPECT_EQ(m.rails, std::vector<std::string>{"VDD"});
    EXPECT_EQ(m.source, le::StaVoltageModelSource::SPICE);
    EXPECT_EQ(m.run_directory, (f.dir / "decks").string());
    EXPECT_EQ(m.method, le::StaVoltageMethod::LOG);
    EXPECT_NEAR(m.delay_max, 0, 1e-5);
    EXPECT_NEAR(m.late_margin, 0, 1e-5);
    EXPECT_TRUE(m.constraint_p95);
    EXPECT_FALSE(m.capacitance_p95) << "none is measured";
    EXPECT_EQ(m.cells, 2);
    EXPECT_EQ(m.voltage_min, 0.8);
    EXPECT_EQ(m.voltage_max, 1.0);
    EXPECT_NEAR(m.max_gap, 0.2, 1e-12);

    // The files keep the voltage and the second library.
    const auto listed = parse_manifest(f.deck("manifest.tcl"));
    ASSERT_TRUE(listed) << text_of(listed);
    EXPECT_EQ(listed->front().point->library_above, "v10");
    EXPECT_EQ(listed->front().point->volts, 0.9);
    const auto again = f.read_again();
    ASSERT_TRUE(again) << text_of(again);
    EXPECT_EQ(f.results(*again).front().library_above, "v10");
    EXPECT_EQ(f.results(*again).front().voltage, 0.9);
    const auto text = f.show({"-csv", (f.dir / "all.csv").string()});
    ASSERT_TRUE(text) << text_of(text);
    EXPECT_TRUE(text->contains("libraries v08, v10")) << *text;
    EXPECT_TRUE(text->contains("at 0.9 V")) << *text;
    EXPECT_TRUE(file_text(f.dir / "all.csv").contains(",v10,0.9\n"));
}

// The method that is nearer to the simulator's is the model's, with that one's margins.
TEST(SpiceVoltages, ALineWhereItIsNearer)
{
    BetweenVoltages f;
    f.pretend(); // 1.25 * sqrt(2) = 1.77 times the values of 1.0 V; a line has 1.5
    ASSERT_TRUE(f.between("v08 v10", "0.9"));
    ASSERT_EQ(f.models().size(), 1u);
    const le::StaVoltageModelData m = f.models().front();
    EXPECT_EQ(m.method, le::StaVoltageMethod::LINEAR);
    EXPECT_NEAR(m.delay_p95, 1 - 1.5 / (1.25 * std::numbers::sqrt2), 1e-4);
    EXPECT_NEAR(m.late_margin, 1.25 * std::numbers::sqrt2 / 1.5 - 1, 1e-4);
    EXPECT_EQ(m.early_margin, 0);
    // The same command again gives the same model, in place of it.
    ASSERT_TRUE(f.between("v10 v08", "0.9"));
    ASSERT_EQ(f.models().size(), 1u);
    EXPECT_EQ(f.models().front().made_by, m.made_by);
    EXPECT_EQ(f.models().front().late_margin, m.late_margin);
}

TEST(SpiceVoltages, SeveralPairs)
{
    BetweenVoltages f;
    f.pretend({"FACTOR=1"});
    (void)f.last_message();
    ASSERT_TRUE(f.between("v12 v08 v10", "1.15 0.9 0.9", {"-type", "arc", "-cells", "INV_X1"}));
    EXPECT_TRUE(f.last_message().contains("16 deck(s) of 1 cell(s) at 2 voltage(s)"));
    const auto text = f.show();
    ASSERT_TRUE(text) << text_of(text);
    EXPECT_TRUE(text->contains("Cells: 1\n")) << *text;
    EXPECT_TRUE(text->contains(" INV_X1 at 0.9 V\n") && text->contains(" INV_X1 at 1.15 V\n")) << *text;
    ASSERT_EQ(f.models().size(), 1u);
    EXPECT_EQ(f.models().front().voltage_max, 1.2);
    EXPECT_EQ(f.models().front().constraint_p95, std::nullopt);
    EXPECT_EQ(f.models().front().made_by,
              "sta_run_spice_library_check -setup ours -libraries {v08 v10 v12} -voltages {0.9 1.15} -cells INV_X1 -type arc -points corners");
    EXPECT_TRUE(f.deck("INV_X1_1_arc.sp").contains("v_VDD=0.9\n"));
    EXPECT_TRUE(f.deck("INV_X1_9_arc.sp").contains("v_VDD=1.15\n"));
    // One pair of the three: the model is for no more than that.
    ASSERT_TRUE(f.between("v08 v10 v12", "1.1", {"-type", "arc", "-cells", "INV_X1"}));
    ASSERT_EQ(f.models().size(), 1u);
    EXPECT_EQ(f.models().front().voltage_min, 1.0);
    EXPECT_EQ(f.models().front().voltage_max, 1.2);
}

// Libraries that have only a nominal voltage, as IHP's.
TEST(SpiceVoltages, WithoutSupplyVoltages)
{
    Checked f;
    for (const auto &[name, volts, factor] : {std::tuple{"n08", 0.8, 2.0}, {"n10", 1.0, 1.0}})
    {
        std::string text = sta::test::at_voltage(nominal_text(), name, volts, factor);
        for (std::size_t at; (at = text.find("pg_pin (")) != std::string::npos;)
            text.erase(at, text.find('}', at) + 1 - at);
        for (const char *related : {"related_power_pin", "related_ground_pin"})
            for (std::size_t at; (at = text.find(related)) != std::string::npos;)
                text.erase(at, text.find(';', at) + 1 - at);
        f.read_library(text);
    }
    for (const char *supply : {"VDD", "VSS"})
        ASSERT_TRUE(f.session.write("supply").create_sta_spice_supply({.setup = f.setup, .supply = supply, .node = supply}));
    f.pretend({"FACTOR=1"});
    const auto run = sta::results::run_spice_library_check(
        f.ctx, *f.engine, Args{"-setup", "ours", "-libraries", "n08 n10", "-voltages", "0.87", "-cells", "INV_X1", "-dir", (f.dir / "decks").string()});
    ASSERT_TRUE(run) << text_of(run);
    const std::string text = file_text(f.dir / "decks" / "INV_X1_1_arc.sp");
    EXPECT_TRUE(text.contains("=0.87\n")) << text;
    const auto models = sta::model::voltage_models(f.session.read().root());
    ASSERT_EQ(models.size(), 1u);
    EXPECT_TRUE(f.session.read().root().get_sta_voltage_model(models.front())->rails.empty());
}

TEST(SpiceVoltages, Refusals)
{
    BetweenVoltages f;
    f.pretend();
    EXPECT_TRUE(is(f.between("v08 v10", "0.8"), "STA-UPF-024", "library v08 has that voltage"));
    EXPECT_TRUE(is(f.between("v08 v10", "1.1"), "STA-UPF-024", "the libraries have 0.8 to 1 V"));
    EXPECT_TRUE(is(f.between("v08 v10", "0.9x"), "STA-UPF-024", "expected volts"));
    EXPECT_TRUE(is(f.between("v08 v10", "nan"), "STA-UPF-024", ""));
    EXPECT_TRUE(is(f.between("v08 v10", ""), "STA-UPF-024", "is empty"));
    EXPECT_TRUE(is(f.between("v08", "0.9"), "STA-UPF-024", ""));
    EXPECT_TRUE(is(f.between("v08 v10", "0.9", {"-type", "constraint"}), "STA-UPF-024", "needs the arcs"));
    EXPECT_TRUE(is(f.between("v08 none", "0.9"), "STA-SPC-018", "no Liberty library is named none"));
    f.read_library(sta::test::at_voltage(nominal_text(), "v14", 1.4, 0.25));
    EXPECT_TRUE(is(f.between("v08 v10 v12 v14", "0.9 1.3"), "STA-UPF-024", "none between 1 and 1.2 V"));
    EXPECT_FALSE(std::filesystem::exists(f.dir / "decks")) << "nothing was written";
    EXPECT_TRUE(f.models().empty());
    EXPECT_EQ(f.runs(), 0u);
}

// Too few values, or values too far off, for a model: the run is there all the same, and an
// earlier model stays.
TEST(SpiceVoltages, NoModel)
{
    BetweenVoltages f;
    f.pretend({"FACTOR=1"});
    ASSERT_TRUE(f.between("v08 v10", "0.9"));
    ASSERT_EQ(f.models().size(), 1u);
    f.pretend({"FACTOR=3"});
    (void)f.last_message();
    const auto run = f.between("v08 v10", "0.9");
    ASSERT_TRUE(run) << text_of(run);
    const std::string said = f.last_message();
    EXPECT_TRUE(said.contains("STA-UPF-027") && said.contains("no voltage model was made") && said.contains("too far apart")) << said;
    EXPECT_FALSE(f.results(*run).empty());
    ASSERT_EQ(f.models().size(), 1u);
    EXPECT_NEAR(f.models().front().late_margin, 0, 1e-5) << "the first one's";
    f.pretend({"SKIP=^s_"});
    ASSERT_TRUE(f.between("v08 v10", "0.9"));
    EXPECT_TRUE(f.last_message().contains("no transition time was compared"));
}

// An arc that only one of the two libraries has.
TEST(SpiceVoltages, ArcsOfOneLibrary)
{
    Checked f;
    f.read_library(sta::test::at_voltage(nominal_text(), "v08", 0.8, 2));
    std::string text = sta::test::at_voltage(nominal_text(), "v10", 1.0, 1);
    const std::size_t flop = text.find("cell (DFF_X1)"), hold = text.find("hold_rising", flop);
    text.replace(hold, 11, "removal_rising");
    f.read_library(text);
    f.pretend({"FACTOR=1"});
    const auto run = sta::results::run_spice_library_check(
        f.ctx, *f.engine, Args{"-setup", "ours", "-libraries", "v08 v10", "-voltages", "0.9", "-cells", "DFF_X1", "-dir", (f.dir / "decks").string()});
    ASSERT_TRUE(run) << text_of(run);
    EXPECT_GT(f.session.read().root().get_sta_correlation_run(*run)->missing, 0);
    EXPECT_TRUE(file_text(f.dir / "decks" / "manifest.tcl").contains("library v10 doesn't have the arc"));
}

TEST(SpiceLibraryCheck, Ngspice)
{
    if (!has_ngspice())
        GTEST_SKIP() << "ngspice isn't installed";
    Checked f;
    const auto run = f.check({"INV_X1", "NAND2_X1", "TBUF_X1", "DFF_X1"});
    ASSERT_TRUE(run) << text_of(run);
    for (const auto &x : f.results(*run))
        EXPECT_TRUE(x.spice_value) << x.deck << " " << x.measure << ": " << x.message;
    const auto text = f.show();
    ASSERT_TRUE(text) << text_of(text);
    std::cout << *text;
}
