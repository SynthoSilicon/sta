// SPICE decks (STA-082, plan §5.16.2, §5.16.3): what is in them, the golden ones,
// and, where ngspice is installed, that it measures every value they ask for. The
// synthetic library's transistor netlists (tests/data/spice) are ours, and have
// nothing to do with its delays.
//
// The golden decks are written by
//   sta_tests --gtest_also_run_disabled_tests --gtest_filter='*WriteGoldenDecks*'

#include "search_fixture.hpp"

#include "delaycalc/nldm.hpp"
#include "graph/timing_graph.hpp"
#include "liberty/store.hpp"
#include "search/paths.hpp"
#include "spice/chain.hpp"
#include "spice/circuit.hpp"
#include "spice/deck_set.hpp"
#include "spice/results.hpp"
#include "spice/runner.hpp"
#include "util/tcl_list.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace sta::test;
    using namespace sta::spice;
    using Quantities = std::vector<Quantity>;

    const std::string spice_dir = (data_dir / "spice").string();
    constexpr double ps = 1e-12, ff = 1e-15;

    std::string file_text(const std::filesystem::path &file)
    {
        std::ifstream in(file);
        std::stringstream out;
        out << in.rdbuf();
        return out.str();
    }

    // A gated clock, a register with a reset, side loads, a tri-state driver and an
    // enable that a case constant holds.
    const char *const gated = R"(
module spiced (clk, en, rst_n, d, oe, q);
  input clk, en, rst_n, d, oe;
  output q;
  wire k, g, q1, n1, n2, one, x;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  ICG_X1 cg (.CK(k), .E(en), .GCK(g));
  DFFR_X1 r1 (.D(d), .CK(g), .RN(rst_n), .Q(q1));
  TIEHI_X1 t (.Z(one));
  NAND2_X1 u1 (.A(q1), .B(one), .Z(n1));
  INV_X1 side (.A(n1), .Z(x));
  AOI21_X1 u2 (.A1(n1), .A2(q1), .B(x), .Z(n2));
  DFF_X1 r2 (.D(n2), .CK(k), .Q(x2));
  TBUF_X1 o (.A(x2), .EN(oe), .Z(q));
endmodule
)";

    struct Spiced : Clocks
    {
        le::StaSpiceSetupId setup;
        le::StaCornerId corner;
        le::RcCornerId rc_corner;

        explicit Spiced(const std::string &design = "spiced", const std::string &text = gated) : Clocks(design, text)
        {
            le::ext::WriteView view = session.write("setup");
            corner = view.root().get_sta_scenario(scenario)->corner;
            le::StaSpiceSetupData data{};
            data.name = "ours";
            data.simulator = le::StaSpiceSimulator::NGSPICE;
            data.cell_netlists = {spice_dir + "/cells.sp"};
            data.step = 1 * ps;
            data.time_limit = 600;
            setup = view.create_sta_spice_setup(data).value();
            EXPECT_TRUE(view.create_sta_spice_model({.setup = setup, .file = spice_dir + "/models.lib", .section = "tt"}));
            rc_corner = view.create_rc_corner({.name = "typ"}).value();
        }

        // The usual constraints, and RC on two nets.
        void constrain()
        {
            sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_input_transition 0.05 [all_inputs]", "set_propagated_clock [all_clocks]",
                 "set_input_delay 0.1 -clock clk [get_ports {en rst_n d oe}]", "set_output_delay 0.1 -clock clk [get_ports q]", "set_load 0.01 [get_ports q]"});
            wire("n1", {"u1/Z", "side/A", "u2/A1"}, 500, 2 * ff);
            wire("g", {"cg/GCK", "r1/CK"}, 300, 1 * ff);
        }

        // Pins in a row, a resistor between each two and a capacitance at each.
        void wire(const std::string &net, const std::vector<std::string> &pins, double ohms, double farads)
        {
            std::shared_ptr<const FlatNetlist> netlist;
            {
                le::ext::ReadView view = session.read();
                netlist = *engine->netlist(view);
            }
            le::ext::WriteView view = session.write("extract");
            le::ext::ParasiticsBuilder rc;
            std::uint32_t last = 0;
            for (std::size_t i = 0; i < pins.size(); ++i)
            {
                const std::uint32_t node = rc.add_node();
                rc.add_pin(node, netlist->pin_occurrence(netlist->find_pin(pins[i])));
                rc.add_capacitor(node, farads);
                if (i > 0)
                    rc.add_resistor(last, node, ohms);
                last = node;
            }
            ASSERT_TRUE(rc.create(view, rc_corner, netlist->net_occurrence(netlist->find_net(net)), "ours"));
        }

        std::vector<TimingPath> paths(std::size_t count = 100, bool hold = true)
        {
            le::ext::ReadView view = session.read();
            const auto slacks = engine->slacks(view, scenario);
            EXPECT_TRUE(slacks) << (slacks ? "" : slacks.error().text);
            return find_paths(**slacks, {.hold = hold, .max_paths = count, .nworst = count, .unique_pins = false});
        }
        std::string pin(const PathPoint &p)
        {
            le::ext::ReadView view = session.read();
            const auto graph = *engine->graph(view);
            return graph->netlist().pin_name(graph->vertices()[p.vertex].pin);
        }
        // The worst path between two pins.
        std::vector<TimingPath> path(const std::string &from, const std::string &to, bool setup_check = true)
        {
            for (TimingPath &p : paths())
                if (pin(p.points.front()) == from && pin(p.points.back()) == to && (p.check.mm == late) == setup_check)
                    return {std::move(p)};
            ADD_FAILURE() << "no path from " << from << " to " << to;
            return {};
        }

        sta::Result<std::vector<PathDecks>> decks(const std::vector<TimingPath> &of, DeckTypes types = {.clock = true}, DeckOptions options = {})
        {
            le::ext::ReadView view = session.read();
            return path_decks(*engine, view, setup, scenario, of, types, options);
        }
        // One deck of one path.
        sta::Result<Deck> deck(const std::vector<TimingPath> &of, const std::string &name, DeckOptions options = {})
        {
            const auto all = decks(of, {.clock = true}, options);
            if (!all)
                return std::unexpected(all.error());
            for (const PathDecks &p : *all)
                for (const NamedDeck &d : p.decks)
                    if (d.name == name)
                        return d.deck;
            return sta::fail("none", name);
        }
    };

    std::string why(const sta::Result<Deck> &deck) { return deck ? "" : deck.error().id + " " + deck.error().text; }

    // A deck without this computer's directories.
    std::string portable(std::string text)
    {
        for (std::size_t at; (at = text.find(spice_dir)) != std::string::npos;)
            text.replace(at, spice_dir.size(), "DATA");
        return text;
    }

    bool has_ngspice() { return std::system("command -v ngspice > /dev/null 2>&1") == 0; }

    // Runs decks in ngspice, and gives each one's measurements.
    std::vector<std::map<std::string, double>> simulate(const std::vector<std::pair<std::string, std::string>> &decks, const std::string &options = {})
    {
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / std::format("sta_spice_decks_{}", getpid());
        std::filesystem::create_directories(dir);
        if (!options.empty())
            std::ofstream(dir / ".spiceinit") << options;
        std::vector<Job> jobs;
        for (const auto &[name, text] : decks)
        {
            const std::string at = (dir / name).string();
            std::ofstream(at + ".sp") << text;
            jobs.push_back({.command = command_for(default_command(le::StaSpiceSimulator::NGSPICE), at + ".sp", at + ".log", dir.string()), .directory = dir.string(), .output = ""});
        }
        std::vector<std::map<std::string, double>> out;
        const auto outcomes = run_jobs(jobs, 4);
        for (std::size_t i = 0; i < jobs.size(); ++i)
        {
            EXPECT_EQ(outcomes[i].status, Outcome::Status::done) << decks[i].first << ": " << outcomes[i].why;
            const std::string log = (dir / (decks[i].first + ".log")).string();
            const auto results = read_results(le::StaSpiceSimulator::NGSPICE, log);
            EXPECT_TRUE(results) << decks[i].first << "\n" << file_text(log).substr(0, 3000) << decks[i].second;
            auto &values = out.emplace_back();
            if (results)
                for (const Measurement &m : results->front())
                    if (m.value)
                        values[m.name] = *m.value;
        }
        std::filesystem::remove_all(dir);
        return out;
    }
}

TEST(SpiceCircuit, TextOfEachPart)
{
    sta::spice::Setup setup;
    setup.data.simulator = le::StaSpiceSimulator::NGSPICE;
    setup.data.step = 1 * ps;
    setup.data.options = {".option reltol=1e-4"};
    setup.models = {{"/m/a.lib", "ss"}, {"/m/b.inc", std::nullopt}};
    setup.cell_netlists = {"/c/cells.sp"};
    setup.temperature = 125;
    Circuit c(setup);
    // Names SPICE can't have, or has already whatever the case.
    EXPECT_EQ(c.name("top/u1[3]"), "top_u1_3_");
    EXPECT_EQ(c.name("TOP_u1_3_"), "TOP_u1_3__2");
    EXPECT_EQ(c.name("GND"), "GND_2");
    const std::string vdd = c.supply("VDD", 0.9);
    EXPECT_EQ(vdd, "VDD");
    EXPECT_EQ(c.supply("VDD", 0.9), "VDD");
    EXPECT_EQ(c.supply("VDD", 0.8), "VDD_2") << "the same name in another library";
    c.comment("a\nb");
    c.resistor("x", "y", 1500);
    c.capacitor("y", 2e-15);
    c.capacitor("y", 0);
    c.cell("u1", {.name = "INV", .ports = {"A", "Z"}}, std::vector<std::string>{"x", "y"});
    const std::vector<std::pair<double, double>> wave{{0, 0}, {1e-9, 0.9}};
    c.source("x", wave);
    c.measure("d_1", {"x", 0.45, true}, {"y", 0.45, false}, 1e-9);
    const std::vector<std::string> title{"a deck"};
    EXPECT_EQ(c.text(title, 2e-9), R"(* a deck
.lib '/m/a.lib' ss
.include '/m/b.inc'
.include '/c/cells.sp'
.temp 125
.option reltol=1e-4

.param v_VDD=0.9
V_VDD VDD 0 'v_VDD'
.param v_VDD_2=0.8
V_VDD_2 VDD_2 0 'v_VDD_2'

* a b
R1 x y 1500
C2 y 0 2e-15
Xu1 x y INV
V_x x 0 PWL( 0 0 1e-09 0.9 )

.tran 1e-12 2e-09
.save v(x) v(y)
.meas tran d_1 TRIG v(x) VAL=0.45 TD=1e-09 RISE=1
+ TARG v(y) VAL=0.45 TD=1e-09 FALL=1
.end
)");
    setup.data.simulator = le::StaSpiceSimulator::SPECTRE;
    EXPECT_TRUE(c.text(title, 2e-9).starts_with("simulator lang=spice\n* a deck\n"));
    EXPECT_FALSE(c.text(title, 2e-9).contains(".save"));
    // Long lines go on with a +.
    c.cell("wide", {.name = "WIDE"}, std::vector<std::string>(40, "a_long_node"));
    std::istringstream lines(c.text(title, 2e-9));
    for (std::string line; std::getline(lines, line);)
        EXPECT_LE(line.size(), 100u);
}

// What a deck has is what STA timed: its cells, RC, loads, levels and values.
TEST(SpiceDecks, StageOfANand)
{
    Spiced f;
    f.constrain();
    const auto path = f.path("r1/CK", "r2/D");
    const auto all = f.decks(path);
    ASSERT_TRUE(all) << all.error().text;
    ASSERT_EQ(all->size(), 1u);
    const PathDecks &p = all->front();
    EXPECT_EQ(p.startpoint, "r1/CK");
    EXPECT_EQ(p.endpoint, "r2/D");
    EXPECT_NEAR(p.slack, path.front().slack(), 1e-20);
    std::vector<std::string> names;
    for (const NamedDeck &d : p.decks)
        names.push_back(d.name + (d.deck ? "" : " " + why(d.deck)));
    EXPECT_EQ(names, (std::vector<std::string>{"p1_s1", "p1_s2", "p1_s3", "p1_s4", "p1_path", "p1_clock"}));

    // Every stage starts with STA's slew, so without crosstalk or derates its values
    // are the ones in the timing graph.
    le::ext::ReadView view = f.session.read();
    const auto delays = *f.engine->delay_calc(view, f.scenario);
    const auto &points = path.front().points;
    std::size_t stage = 0;
    for (std::size_t i = 1; i < points.size(); i += 2, ++stage)
    {
        const auto &cell = delays->edge(points[i].edge), &net = delays->edge(points[i + 1].edge);
        const int in = points[i - 1].rf, out = points[i].rf;
        const Quantities &q = p.decks[stage].deck->quantities;
        EXPECT_EQ(q[0].name, "d_0");
        EXPECT_NEAR(q[0].value, cell.delay[late][in][out], 1e-18);
        EXPECT_EQ(q[1].name, "s_0");
        EXPECT_NEAR(q[1].value, 0.6 * cell.slew[late][in][out], 1e-18);
        const std::string load = delays->graph().netlist().pin_name(delays->graph().vertices()[points[i + 1].vertex].pin);
        bool found = false;
        for (const Quantity &x : q)
            if (x.to == load && x.kind == Quantity::Kind::delay)
            {
                found = true;
                EXPECT_NEAR(x.value, cell.delay[late][in][out] + net.delay[late][out][out], 1e-18);
            }
        EXPECT_TRUE(found) << load;
    }
}

TEST(SpiceDecks, PathValuesFollowTheirOwnSlews)
{
    Spiced f;
    f.constrain();
    const auto deck = f.deck(f.path("r1/CK", "r2/D"), "p1_path");
    ASSERT_TRUE(deck) << why(deck);
    double arrival = 0;
    int n = 0;
    for (const Quantity &q : deck->quantities)
        if (q.kind == Quantity::Kind::delay)
        {
            EXPECT_EQ(q.name, std::format("d_{}", ++n));
            arrival += q.value;
        }
        else if (q.kind == Quantity::Kind::arrival)
            EXPECT_EQ(q.from, "r1/CK");
    // Through r1, u1, side and u2, each with its net.
    EXPECT_EQ(n, 8);
    EXPECT_NEAR(deck->quantities[3 * 7].value, arrival, 1e-18);
}

// Derates and crosstalk don't change what a deck expects.
TEST(SpiceDecks, ValuesAreNominal)
{
    Spiced f;
    f.constrain();
    const auto before = f.deck(f.path("r1/CK", "r2/D"), "p1_path");
    f.sdc({"set_timing_derate -late 1.3", "set_timing_derate -early 0.8"});
    const auto after = f.deck(f.path("r1/CK", "r2/D"), "p1_path");
    ASSERT_TRUE(before && after);
    EXPECT_EQ(before->text, after->text);
}

// A deck is of the timing as it is now.
TEST(SpiceDecks, FollowEdits)
{
    Spiced f;
    f.constrain();
    const auto text = [&](DeckOptions options = {})
    {
        const auto deck = f.deck(f.path("r1/CK", "r2/D"), "p1_path", options);
        EXPECT_TRUE(deck) << why(deck);
        return deck ? deck->text : "";
    };
    const std::string first = text();
    std::string last = first;
    const auto differs = [&](const char *what)
    {
        const std::string now = text();
        EXPECT_NE(now, last) << what;
        last = now;
    };
    f.wire("n1", {"u1/Z", "side/A", "u2/A1"}, 900, 2 * ff);
    differs("RC");
    f.swap("side", "INV_X2");
    differs("a side load");
    const auto edit = [&](auto change)
    {
        le::ext::WriteView view = f.session.write("edit");
        change(view);
    };
    edit([&](auto &view) { EXPECT_TRUE(view.update_sta_corner(f.corner, {.voltage = 0.8})); });
    differs("the corner's voltage");
    edit([&](auto &view) { EXPECT_TRUE(view.create_sta_supply_voltage({.corner = f.corner, .name = "VDD", .voltage = 0.85})); });
    differs("a supply's voltage");
    edit([&](auto &view) { EXPECT_TRUE(view.update_sta_corner(f.corner, {.temperature = 85})); });
    differs("the temperature");
    edit([&](auto &view) { EXPECT_TRUE(view.update_sta_spice_setup(f.setup, {.step = 2 * ps})); });
    differs("the setup");
    f.sdc({"set_input_transition 0.2 [get_ports clk]"});
    differs("a slew");
    edit([&](auto &view) { EXPECT_TRUE(view.update_rc_corner(f.rc_corner, {.resistance_scale = 1.5})); });
    differs("the RC corner's scale");
    for (int i = 0; i < 8; ++i)
        ASSERT_TRUE(*f.session.write().undo());
    EXPECT_EQ(text(), first);
}

TEST(SpiceDecks, SideLoadsAsCapacitances)
{
    Spiced f;
    f.constrain();
    const auto path = f.path("r1/CK", "r2/D");
    const auto cells = f.deck(path, "p1_s2"), caps = f.deck(path, "p1_s2", {.load_cells = false});
    ASSERT_TRUE(cells && caps);
    EXPECT_TRUE(cells->text.contains("Xside ") && cells->text.contains("Xu2 "));
    EXPECT_FALSE(caps->text.contains("Xside ") || caps->text.contains("Xu2 "));
    // u1 drives side/A and u2/A1, each with its wire's 2 fF.
    EXPECT_EQ(caps->quantities.size(), 6u);
    EXPECT_TRUE(caps->text.contains(" INV_X1") == false);
}

// Through the clock gate, which has to be enabled first, from the clock's port.
TEST(SpiceDecks, ClockTree)
{
    Spiced f;
    f.constrain();
    const auto path = f.path("r1/CK", "r2/D");
    const auto deck = f.deck(path, "p1_path", {.clock_tree = true});
    ASSERT_TRUE(deck) << why(deck);
    EXPECT_EQ(deck->quantities.front().from, "clk");
    EXPECT_TRUE(deck->text.contains("Xcg ") && deck->text.contains("Xc0 ") && deck->text.contains("Xr1 "));
    const auto clock = f.deck(path, "p1_clock");
    ASSERT_TRUE(clock) << why(clock);
    EXPECT_EQ(clock->type, DeckType::clock);
    EXPECT_EQ(clock->quantities.back().to, "r2/CK");
    EXPECT_EQ(clock->quantities.front().from, "clk");
}

TEST(SpiceDecks, WhatCantBeMade)
{
    Spiced f;
    f.constrain();
    const auto path = f.path("r1/CK", "r2/D");
    // A netlist without one of the cells.
    const std::string file = (std::filesystem::temp_directory_path() / std::format("sta_spice_decks_{}.sp", getpid())).string();
    std::ofstream(file) << ".subckt NAND2_X1 A B Z VDD VSS\n.ends\n.subckt INV_X1 A Z VDD VSS\n.ends\n.subckt AOI21_X1 A1 A2 B Z VDD VSS\n.ends\n";
    ASSERT_TRUE(f.session.write("edit").update_sta_spice_setup(f.setup, {.cell_netlists = std::vector{file}}));
    const auto all = f.decks(path);
    ASSERT_TRUE(all);
    const auto &decks = all->front().decks;
    EXPECT_EQ(why(decks[0].deck), "STA-SPC-012 cell DFFR_X1 has no .subckt in the setup's cell_netlists");
    EXPECT_TRUE(decks[1].deck) << why(decks[1].deck) << ": others are made";
    const std::string text = manifest(*all);
    EXPECT_TRUE(text.contains("-deck p1_s1.sp -scenario")) << text;
    EXPECT_TRUE(text.contains("-error {STA-SPC-012 cell DFFR_X1 has no .subckt in the setup's cell_netlists}")) << text;
    // None at all.
    std::filesystem::remove(file);
    const auto none = f.decks(path);
    ASSERT_FALSE(none);
    EXPECT_EQ(none.error().id, "STA-SPC-004");
}

TEST(SpiceDecks, FilesAndManifest)
{
    Spiced f;
    f.constrain();
    const auto all = f.decks(f.path("r1/CK", "r2/D"));
    ASSERT_TRUE(all);
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / std::format("sta_spice_files_{}/new", getpid());
    ASSERT_TRUE(write_decks(dir.string(), *all));
    std::istringstream lines(file_text(dir / "manifest.tcl"));
    int commands = 0;
    for (std::string line; std::getline(lines, line);)
    {
        if (line.starts_with("#"))
            continue;
        ++commands;
        const auto words = sta::util::split_tcl_list(line);
        ASSERT_TRUE(words) << line;
        std::map<std::string, std::string> flags;
        for (std::size_t i = 1; i + 1 < words->size(); i += 2)
            flags[(*words)[i]] = (*words)[i + 1];
        EXPECT_EQ(words->front(), "sta_spice_deck");
        EXPECT_EQ(flags["-check"], "setup");
        EXPECT_EQ(flags["-startpoint"], "r1/CK");
        EXPECT_EQ(flags["-start_edge"], "rise");
        EXPECT_EQ(flags["-endpoint"], "r2/D");
        // Every measure is in the deck.
        const std::string deck = file_text(dir / flags["-deck"]);
        const auto measures = *sta::util::split_tcl_list(flags["-measures"]);
        EXPECT_FALSE(measures.empty());
        for (const std::string &measure : measures)
        {
            const auto parts = *sta::util::split_tcl_list(measure);
            ASSERT_EQ(parts.size(), 7u) << measure;
            EXPECT_TRUE(deck.contains(".meas tran " + parts[0] + " ")) << measure;
        }
    }
    EXPECT_EQ(commands, 6);
    // A file where the directory should be.
    std::ofstream(dir.parent_path() / "file") << "x";
    const auto refused = write_decks((dir.parent_path() / "file").string(), *all);
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().id, "STA-SPC-014");
    std::filesystem::remove_all(dir.parent_path());
}

namespace
{
    std::map<std::string, std::string> golden_decks()
    {
        Spiced f;
        f.constrain();
        const auto path = f.path("r1/CK", "r2/D");
        std::map<std::string, std::string> out;
        for (const auto &[file, name, options] : std::vector<std::tuple<std::string, std::string, DeckOptions>>{
                 {"stage_register.sp", "p1_s1", {}}, {"stage_nand.sp", "p1_s2", {}}, {"path.sp", "p1_path", {}},
                 {"path_from_clock.sp", "p1_path", {.load_cells = false, .clock_tree = true}}, {"clock.sp", "p1_clock", {}}})
        {
            const auto deck = f.deck(path, name, options);
            EXPECT_TRUE(deck) << file << ": " << why(deck);
            out[file] = deck ? portable(deck->text) : "";
        }
        const auto all = f.decks(path);
        out["manifest.tcl"] = manifest(*all);
        return out;
    }
}

TEST(SpiceDecks, Golden)
{
    for (const auto &[file, text] : golden_decks())
        EXPECT_EQ(text, file_text(data_dir / "spice/decks" / file)) << file;
}

TEST(SpiceDecks, DISABLED_WriteGoldenDecks)
{
    std::filesystem::create_directories(data_dir / "spice/decks");
    for (const auto &[file, text] : golden_decks())
        std::ofstream(data_dir / "spice/decks" / file) << text;
}

// From an input port, and through a latch: with a reduced net and a constant.
TEST(SpiceDecks, PortsLatchesAndReducedNets)
{
    Spiced f("latched", R"(
module latched (clk, d, e, q);
  input clk, d, e;
  output q;
  wire a, b, c, n, x;
  NAND2_X1 u0 (.A(d), .B(e), .Z(b));
  DFF_X1 r (.D(b), .CK(clk), .Q(a));
  INV_X1 ck (.A(clk), .Z(n));
  LATCH_X1 l (.D(a), .G(n), .Q(c));
  INV_X1 u1 (.A(c), .Z(x));
  DFF_X1 s (.D(x), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_input_transition 0.05 [all_inputs]", "set_propagated_clock [all_clocks]",
           "set_input_delay 0.1 -clock clk [get_ports {d e}]", "set_output_delay 0.1 -clock clk [get_ports q]", "set_case_analysis 1 [get_ports e]"});
    {
        std::shared_ptr<const FlatNetlist> netlist;
        {
            le::ext::ReadView view = f.session.read();
            netlist = *f.engine->netlist(view);
        }
        le::NetParasiticsData data;
        data.rc_corner = f.rc_corner;
        data.net = netlist->net_occurrence(netlist->find_net("b"));
        data.source = "spef:r.spef";
        data.node_count = 2;
        data.node_pins = {netlist->pin_occurrence(netlist->find_pin("u0/Z")), netlist->pin_occurrence(netlist->find_pin("r/D"))};
        data.node_pin_index = le::SharedArray<unsigned int>{0u, 1u};
        data.c1 = 3 * ff;
        data.r = 2000;
        data.c2 = 8 * ff;
        ASSERT_TRUE(f.session.write("reduced").create_net_parasitics(data));
    }
    const auto from_port = f.deck(f.path("d", "r/D"), "p1_path");
    ASSERT_TRUE(from_port) << why(from_port);
    EXPECT_EQ(from_port->quantities.front().from, "d");
    EXPECT_TRUE(from_port->text.contains("\nV_d d 0 PWL(")) << from_port->text;
    EXPECT_TRUE(from_port->text.contains("\nXu0 d VDD u0_Z VDD VSS NAND2_X1\n")) << from_port->text;
    EXPECT_TRUE(from_port->text.contains(" u0_Z b_1 2000\n") && from_port->text.contains(" u0_Z 0 3e-15\n") && from_port->text.contains(" b_1 0 8e-15\n")) << from_port->text;
    const auto port_net = f.deck(f.path("d", "r/D"), "p1_s1");
    ASSERT_TRUE(port_net) << why(port_net);
    EXPECT_EQ(port_net->quantities.front().name, "d_1");
    EXPECT_EQ(port_net->quantities.front().to, "u0/A");

    // Every path, the ones through the latch from its clock too.
    std::vector<std::pair<std::string, std::string>> texts;
    std::vector<Quantities> wanted;
    bool latch = false;
    for (const bool tree : {false, true})
    {
        const auto all = f.decks(f.paths(), {.clock = !tree}, {.clock_tree = tree});
        ASSERT_TRUE(all);
        for (const PathDecks &p : *all)
            for (const NamedDeck &d : p.decks)
            {
                ASSERT_TRUE(d.deck) << d.name << " from " << p.startpoint << " to " << p.endpoint << ": " << why(d.deck);
                latch = latch || d.deck->text.contains("* l: G rise to Q ");
                texts.emplace_back(d.name + (tree ? "_t" : ""), d.deck->text);
                wanted.push_back(d.deck->quantities);
            }
    }
    EXPECT_TRUE(latch);

    // Data that comes while the latch is open starts there, whatever the clock does.
    f.sdc({"create_clock -name clk -period 0.3 [get_ports clk]"});
    f.wire("a", {"r/Q", "l/D"}, 20000, 10 * ff);
    int borrowed = 0;
    for (const TimingPath &path : f.paths())
        if (path.start == sta::search::Fanin::Kind::borrow)
        {
            const auto deck = f.deck({path}, "p1_path", {.clock_tree = true});
            ASSERT_TRUE(deck) << why(deck);
            EXPECT_EQ(deck->quantities.front().from, "l/D");
            texts.emplace_back(std::format("borrow{}", ++borrowed), deck->text);
            wanted.push_back(deck->quantities);
        }
    EXPECT_GT(borrowed, 0);

    // A clock made at a register's own pin has no way to be measured.
    f.sdc({"create_clock -name near -period 2 [get_pins s/CK]"});
    int near = 0;
    for (const TimingPath &path : f.paths())
        if (f.pin(path.points.back()) == "s/D" && path.capture_clock.size() == 1)
        {
            ++near;
            const auto all = f.decks({path});
            ASSERT_TRUE(all);
            EXPECT_EQ(all->front().decks.back().name, "p1_path");
        }
    EXPECT_GT(near, 0);

    if (!has_ngspice())
        return;
    const auto measured = simulate(texts);
    for (std::size_t i = 0; i < texts.size(); ++i)
        for (const Quantity &q : wanted[i])
            ASSERT_TRUE(measured[i].contains(q.name)) << texts[i].first << " " << q.name << "\n" << texts[i].second;
}

namespace
{
    // A small library of its own text, for what the synthetic ones don't have.
    struct Small
    {
        le::Session session;
        std::shared_ptr<const liberty::CompiledLibraries> compiled;
        le::StaCornerId corner;
        sta::spice::Setup setup;
        std::string file;
        std::optional<CellNetlists> netlists;

        Small(const std::string &cells, const std::string &subckts)
        {
            le::ext::register_all();
            {
                le::ext::WriteView view = session.write("read");
                std::vector<decltype(liberty::build_files({}))::value_type> builds;
                builds.push_back(liberty::build_text("library (t) { time_unit : \"1ns\"; capacitive_load_unit (1, pf);\n" + cells + "\n}", "t.lib"));
                EXPECT_TRUE(liberty::load_libraries(view, std::move(builds), {"t.lib"}));
                corner = view.create_sta_corner({.name = "tt"}).value();
            }
            compiled = liberty::CompiledLibraries::compile(session.read().root(), nullptr, true);
            file = (std::filesystem::temp_directory_path() / std::format("sta_spice_small_{}.sp", getpid())).string();
            std::ofstream(file) << subckts;
            setup.data.simulator = le::StaSpiceSimulator::NGSPICE;
            setup.data.step = 1 * ps;
            setup.cell_netlists = {file};
            auto read = CellNetlists::read(setup.cell_netlists);
            EXPECT_TRUE(read);
            netlists = std::move(*read);
        }
        ~Small() { std::filesystem::remove(file); }

        const liberty::CompiledLibrary &library() const { return *compiled->libraries().front(); }
        // The first arc's deck, for a slew in the library's terms.
        sta::Result<Deck> deck(const char *cell_name, bool from_rise, bool to_rise, double slew) const
        {
            const auto &cell = *library().cell(cell_name);
            le::ext::ReadView view = const_cast<le::Session &>(session).read();
            const Thresholds thresholds = Thresholds::of(&library());
            return arc_deck(view.root(), setup, *netlists, corner,
                            {library(), cell, cell.arcs.front(), from_rise, to_rise, thresholds.to_canonical(slew, from_rise ? rise : fall), 5 * ff});
        }
        // One of the source's (time, volts).
        static std::string source(const sta::Result<Deck> &deck)
        {
            if (!deck)
                return why(deck);
            std::string text = deck->text.substr(deck->text.find("V_A A 0 PWL("));
            return text.substr(0, text.find(')') + 1);
        }
    };

    const char *const inverter = R"(cell (INV) { pin (A) { direction : input; WAVE } pin (Z) { direction : output; function : "!A";
      timing () { related_pin : "A"; cell_rise (scalar) { values ("0.02"); } cell_fall (scalar) { values ("0.02"); }
                  rise_transition (scalar) { values ("0.03"); } fall_transition (scalar) { values ("0.03"); } } } })";
    std::string with_wave(const std::string &attributes) { return std::string(inverter).replace(std::string(inverter).find("WAVE"), 4, attributes); }
}

// An input switches as it did when its library was made.
TEST(SpiceDecks, DriverWaveforms)
{
    const std::string head = R"(
voltage_map (VDD, 1); voltage_map (VSS, 0); nom_voltage : 1;
slew_lower_threshold_pct_rise : 20; slew_upper_threshold_pct_rise : 80; slew_lower_threshold_pct_fall : 10; slew_upper_threshold_pct_fall : 80;
lu_table_template (w) { variable_1 : input_net_transition; variable_2 : normalized_voltage; index_1 ("0.1, 0.2"); index_2 ("0, 0.2, 0.8, 0.9, 1"); }
normalized_driver_waveform (w) { driver_waveform_name : "bent"; index_1 ("0.1, 0.2"); index_2 ("0, 0.2, 0.8, 0.9, 1");
  values ("0, 0.02, 0.12, 0.145, 0.2", "0, 0.04, 0.24, 0.29, 0.4"); }
)";
    const std::string subckt = ".subckt INV A Z VDD VSS\n.ends\n";
    const auto with = [&](const std::string &attributes, bool from_rise, double slew)
    {
        Small f(head + with_wave(attributes), subckt);
        f.setup.supply_nodes = {{"VDD", "VDD"}, {"VSS", "VSS"}};
        return Small::source(f.deck("INV", from_rise, !from_rise, slew * ns));
    };
    // The change is at one gap: 2 x 20 ps + 4 x the slowest slew + 100 ps.
    EXPECT_EQ(with("", true, 0.12), "V_A A 0 PWL( 0 0 9.4e-10 0 1.14e-09 1 )");
    const std::string bent = "driver_waveform : bent;";
    // Between the table's slews; from 20 % to 80 % takes the slew.
    EXPECT_EQ(with(bent, true, 0.12), "V_A A 0 PWL( 0 0 9.4e-10 0 9.64e-10 0.2 1.084e-09 0.8 1.114e-09 0.9 1.18e-09 1 )");
    // Slower than the table has: its last one, stretched.
    EXPECT_EQ(with(bent, true, 0.3), "V_A A 0 PWL( 0 0 2.14e-09 0 2.2e-09 0.2 2.5e-09 0.8 2.575e-09 0.9 2.74e-09 1 )");
    // A falling one goes the same way down: its thresholds are at 0.2 and 0.9 of it.
    EXPECT_EQ(with("driver_waveform_fall : bent;", false, 0.125), "V_A A 0 PWL( 0 1 8.54285714e-10 1 8.74285714e-10 0.8 9.74285714e-10 0.2 9.99285714e-10 0.1\n+ 1.05428571e-09 0 )");
    EXPECT_EQ(with("driver_waveform_rise : bent;", false, 0.125), "V_A A 0 PWL( 0 1 8.54285714e-10 1 1.03285714e-09 0 )");
}

// Where a supply's voltage comes from.
TEST(SpiceDecks, SupplyVoltages)
{
    const std::string subckt = ".subckt INV A Z vp vn\n.ends\n";
    const auto rails = [](const sta::Result<Deck> &deck)
    {
        if (!deck)
            return why(deck);
        const std::size_t from = deck->text.find(".param"), to = deck->text.find("\n\n", from);
        return deck->text.substr(from, to - from);
    };
    const auto set_corner = [](Small &f, le::StaCornerChanges changes) { EXPECT_TRUE(f.session.write("corner").update_sta_corner(f.corner, changes)); };
    const auto give = [](Small &f, const char *name, double volts)
    { EXPECT_TRUE(f.session.write("supply").create_sta_supply_voltage({.corner = f.corner, .name = name, .voltage = volts})); };
    {
        // No pg_pins: by the setup's names of the netlist's nodes.
        Small f("voltage_map (VDD, 0.9); voltage_map (VSS, 0); nom_voltage : 0.9;" + with_wave(""), subckt);
        f.setup.supply_nodes = {{"VDD", "vp"}, {"VSS", "vn"}};
        const auto now = [&] { return rails(f.deck("INV", true, false, 0.1 * ns)); };
        const std::string vss = "\n.param v_VSS=0\nV_VSS VSS 0 'v_VSS'";
        EXPECT_EQ(now(), ".param v_VDD=0.9\nV_VDD VDD 0 'v_VDD'" + vss);
        set_corner(f, {.voltage = 0.8});
        EXPECT_EQ(now(), ".param v_VDD=0.8\nV_VDD VDD 0 'v_VDD'" + vss) << "the corner's voltage is the library's nominal one's";
        give(f, "VDD", 0.7);
        EXPECT_EQ(now(), ".param v_VDD=0.7\nV_VDD VDD 0 'v_VDD'" + vss) << "but a supply's own is stronger";
    }
    {
        Small f(with_wave(""), subckt);
        f.setup.supply_nodes = {{"VDD", "vp"}, {"VSS", "vn"}};
        const auto now = [&] { return rails(f.deck("INV", true, false, 0.1 * ns)); };
        EXPECT_EQ(now(), "STA-SPC-013 cell INV: corner tt and the library have no voltage for VDD");
        give(f, "VDD", 0.7);
        EXPECT_EQ(now(), "STA-SPC-013 cell INV: corner tt and the library have no voltage for VSS");
        give(f, "VSS", 0);
        EXPECT_EQ(now(), ".param v_VDD=0.7\nV_VDD VDD 0 'v_VDD'\n.param v_VSS=0\nV_VSS VSS 0 'v_VSS'");
    }
}

// Cells in a row, made ready by one source.
TEST(SpiceChain, OneSourceForAll)
{
    Clocks f("spiced", gated);
    le::ext::ReadView view = f.session.read();
    std::map<std::string, sta::Result<CellLogic>> logic;
    const auto &library = *f.libraries->libraries().front();
    struct Arc
    {
        const char *cell, *from, *to;
        bool from_rise, to_rise;
    };
    std::string following; // for each cell, whether it follows its input from low and from high
    // The phases as text: "0 | src+ 1:RN+ src-".
    const auto run = [&](const std::vector<Arc> &arcs)
    {
        following.clear();
        std::vector<Link> links;
        for (const Arc &a : arcs)
        {
            const auto &cell = *library.cell(a.cell);
            const auto &cell_logic = logic.try_emplace(a.cell, CellLogic::build(view.root(), cell)).first->second;
            for (const auto &arc : cell.arcs)
                if (!sta::graph::is_check(arc.timing_type) && arc.from_pin == cell.pin(a.from) && arc.to_pin == cell.pin(a.to))
                {
                    auto way = sensitize(*cell_logic, cell, arc, a.from_rise, a.to_rise);
                    EXPECT_TRUE(way) << a.cell;
                    links.push_back({&*cell_logic, arc.from_pin, arc.to_pin, a.from_rise, a.to_rise, std::move(*way), std::format("u{}", links.size())});
                    following += std::format("{:d}{:d} ", follows(links.back(), false), follows(links.back(), true));
                    break;
                }
        }
        const auto made = chain(links, arcs.empty() || arcs.front().from_rise);
        if (!made)
            return made.error().id + " " + made.error().text;
        std::string out = made->start ? "1 |" : "0 |";
        for (const Phase &p : made->phases)
            out += std::format(" {}{}", p.link < 0 ? "src" : std::format("{}:{}", p.link, library.cell(arcs[p.link].cell)->pins[p.pin].name), p.rise ? "+" : "-");
        return out;
    };
    const Arc inv{"INV_X1", "A", "Z", true, false}, inv_down{"INV_X1", "A", "Z", false, true};
    EXPECT_EQ(run({}), "0 | src+");
    EXPECT_EQ(run({inv, inv_down}), "0 | src+");
    EXPECT_EQ(run({inv_down}), "1 | src-");
    // A register stores the other value with a clock pulse first.
    const Arc ff{"DFF_X1", "CK", "Q", true, true};
    EXPECT_EQ(run({ff}), "0 | src+ 0:D+ src- src+");
    EXPECT_EQ(run({ff, inv}), "0 | src+ 0:D+ src- src+");
    EXPECT_EQ(run({inv_down, ff}), "1 | src- 1:D+ src+ src-") << "through an inverter";
    // The clock gate first, then the register behind it.
    const Arc gate{"ICG_X1", "CK", "GCK", true, true};
    EXPECT_EQ(run({gate, ff}), "0 | src+ 1:D+ src- src+");
    // A register clocked by another one's output, which rises only once.
    EXPECT_EQ(run({ff, ff}), "STA-SPC-011 u0 can't be made ready to switch together with the cells around it");

    run({inv, inv_down, ff, {"NAND2_X1", "A", "Z", true, false}});
    EXPECT_EQ(following, "11 11 00 11 ");
    // An open latch does; its enable only lets the data out. A clock gate that
    // is on does once its clock has been low.
    run({{"LATCH_X1", "D", "Q", true, true}, {"LATCH_X1", "G", "Q", true, true}, gate});
    EXPECT_EQ(following, "11 00 10 ");
}

// Every path of the design, every way: ngspice measures each value.
TEST(SpiceDecks, NgspiceMeasuresEveryPath)
{
    if (!has_ngspice())
        GTEST_SKIP() << "ngspice isn't installed";
    Spiced f;
    f.constrain();
    const auto paths = f.paths();
    ASSERT_GT(paths.size(), 10u);
    std::map<std::string, Quantities> unique; // decks repeat between paths
    std::vector<std::pair<std::string, std::string>> texts;
    std::vector<Quantities> wanted;
    int impossible = 0, enabled = 0;
    for (const bool tree : {false, true})
    {
        const auto all = f.decks(paths, {.clock = !tree}, {.load_cells = !tree, .clock_tree = tree});
        ASSERT_TRUE(all) << all.error().text;
        for (const PathDecks &p : *all)
            for (const NamedDeck &d : p.decks)
            {
                // The enable's arcs have no sense, so timing also has edges that can't
                // happen; and switching off has no level to measure.
                if (p.startpoint == "oe" && d.deck && d.deck->text.contains("* o: EN rise to Z "))
                    ++enabled;
                if (!d.deck && (why(d.deck).contains("TBUF_X1: EN ") || why(d.deck).contains("o: an output that is switched off")))
                {
                    ++impossible;
                    continue;
                }
                ASSERT_TRUE(d.deck) << d.name << " from " << p.startpoint << " to " << p.endpoint << ": " << why(d.deck);
                if (!unique.try_emplace(d.deck->text, d.deck->quantities).second)
                    continue;
                texts.emplace_back(d.name + (tree ? "_t" : ""), d.deck->text);
                wanted.push_back(d.deck->quantities);
            }
    }
    EXPECT_GT(impossible, 0);
    EXPECT_GT(enabled, 0);
    const auto measured = simulate(texts);
    int count = 0;
    for (std::size_t i = 0; i < texts.size(); ++i)
        for (const Quantity &q : wanted[i])
        {
            ASSERT_TRUE(measured[i].contains(q.name)) << texts[i].first << " " << q.name << "\n" << texts[i].second;
            const double v = measured[i].at(q.name);
            ++count;
            if (q.kind == Quantity::Kind::slew)
                EXPECT_GT(v, 0) << texts[i].first << " " << q.name;
            EXPECT_LT(std::abs(v), 500 * ps) << texts[i].first << " " << q.name;
        }
    std::cout << texts.size() << " decks, " << count << " values\n";
}

// A register's check at the end of a path: its last stage and the clock's way there.
TEST(SpiceDecks, ConstraintInPlace)
{
    Spiced f;
    f.constrain();
    const auto deck = [&](const std::vector<TimingPath> &path, DeckOptions options = {})
    {
        const auto all = f.decks(path, {.stage = false, .path = false, .constraint = true}, options);
        EXPECT_TRUE(all);
        EXPECT_EQ(all->front().decks.size(), 1u);
        EXPECT_EQ(all->front().decks.front().name, "p1_constraint");
        return all->front().decks.front().deck;
    };
    const auto path = f.path("r1/CK", "r2/D");
    const auto in_place = deck(path);
    ASSERT_TRUE(in_place) << why(in_place);
    EXPECT_EQ(in_place->type, DeckType::constraint);
    // Only the last stage, and the clock at the register's pin.
    for (const char *cell : {"Xu2 ", "Xr2 "})
        EXPECT_TRUE(in_place->text.contains(cell)) << cell << in_place->text;
    for (const char *cell : {"Xr1 ", "Xu1 ", "Xc0 ", "Xcg ", "Xside "})
        EXPECT_FALSE(in_place->text.contains(cell)) << cell << in_place->text;
    ASSERT_EQ(in_place->quantities.size(), 1u);
    const Quantity &q = in_place->quantities.front();
    EXPECT_EQ(q.kind, Quantity::Kind::margin);
    EXPECT_EQ(q.from, "r2/D");
    EXPECT_EQ(q.to, "r2/CK");
    EXPECT_TRUE(q.to_rise);
    EXPECT_NEAR(q.value, path.front().check.value, 1e-15) << "there is no derate";
    EXPECT_NEAR(slack_with(path.front().check, q.value), path.front().slack(), 1e-15);
    EXPECT_NEAR(slack_with(path.front().check, q.value + 5 * ps), path.front().slack() - 5 * ps, 1e-15);
    ASSERT_TRUE(in_place->constraint);
    EXPECT_EQ(in_place->constraint->at(in_place->constraint->ample), in_place->text);
    EXPECT_TRUE(in_place->constraint->at(-1 * ps).contains("\n.param sta_margin=-1e-12\n"));

    // With the clock's cells, and what else they drive.
    const auto tree = deck(path, {.clock_tree = true});
    ASSERT_TRUE(tree) << why(tree);
    for (const char *cell : {"Xu2 ", "Xr2 ", "Xc0 ", "Xcg "})
        EXPECT_TRUE(tree->text.contains(cell)) << cell << tree->text;
    EXPECT_EQ(tree->quantities.front().value, q.value);

    // For hold the clock comes first.
    const auto hold = deck(f.path("r1/CK", "r2/D", false));
    ASSERT_TRUE(hold) << why(hold);
    EXPECT_EQ(hold->quantities.front().from, "r2/CK");
    EXPECT_EQ(hold->quantities.front().to, "r2/D");

    // From a port: its net's source; the clock comes through a clock gate that is on.
    const auto port = deck(f.path("d", "r1/D"), {.clock_tree = true});
    ASSERT_TRUE(port) << why(port);
    EXPECT_TRUE(port->text.contains("Xcg ")) << port->text;
    EXPECT_TRUE(port->text.contains("\nXc0 ")) << port->text;
    EXPECT_TRUE(port->text.contains("\nR")) << "the gated net's";

    // The manifest has what the search needs.
    const auto all = f.decks(path, {.stage = false, .path = false, .constraint = true});
    const std::string text = manifest(*all);
    EXPECT_TRUE(text.contains(" -type constraint ")) << text;
    EXPECT_TRUE(text.contains("{t_pair margin r2/D ")) << text;
    EXPECT_TRUE(text.contains(" -search {ample ")) << text;

    // An output has no such check.
    std::vector<TimingPath> output;
    for (TimingPath &p : f.paths())
        if (f.pin(p.points.back()) == "q" && output.empty())
            output.push_back(std::move(p));
    ASSERT_FALSE(output.empty());
    EXPECT_TRUE(f.decks(output, {.stage = false, .path = false, .constraint = true})->front().decks.empty());
}

// A register whose data is its clock.
TEST(SpiceDecks, ConstraintOfOneNet)
{
    Spiced f("same", "module same (clk, q); input clk; output q; wire k; CKBUF_X1 c0 (.A(clk), .Z(k)); DFF_X1 r (.D(k), .CK(k), .Q(q)); endmodule");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_propagated_clock [all_clocks]", "set_input_transition 0.05 [all_inputs]"});
    const auto paths = f.paths();
    int seen = 0;
    for (const TimingPath &p : paths)
        for (const bool tree : {false, true})
        {
            const auto all = f.decks({p}, {.stage = false, .path = false, .constraint = true}, {.clock_tree = tree});
            ASSERT_TRUE(all);
            for (const NamedDeck &d : all->front().decks)
            {
                ++seen;
                if (tree)
                    EXPECT_EQ(why(d.deck), "STA-SPC-010 r/D: its data and its clock both come through c0/Z");
                else
                    EXPECT_TRUE(d.deck) << why(d.deck);
            }
        }
    EXPECT_GT(seen, 0);
}

// Every check at the end of a path of the design, both ways, in ngspice.
TEST(SpiceDecks, NgspiceFindsEveryConstraintInPlace)
{
    if (!has_ngspice())
        GTEST_SKIP() << "ngspice isn't installed";
    Spiced f;
    f.constrain();
    std::vector<ConstraintDeck> decks;
    std::vector<std::string> names, what;
    std::map<std::string, int> known;
    std::map<std::pair<int, int>, int> both; // of a path, by whether it has the clock's cells
    int number = 0;
    for (const TimingPath &path : f.paths())
    {
        ++number;
        for (const bool tree : {false, true})
        {
            const auto all = f.decks({path}, {.stage = false, .path = false, .constraint = true}, {.clock_tree = tree});
            ASSERT_TRUE(all) << all.error().text;
            for (const NamedDeck &d : all->front().decks)
            {
                // The library gives the reset's recovery for both edges, though only one ends it.
                if (!d.deck && all->front().endpoint == "r1/RN" && !all->front().end_rise)
                {
                    EXPECT_TRUE(why(d.deck).ends_with("whichever edge comes first, the cell ends the same")) << why(d.deck);
                    continue;
                }
                ASSERT_TRUE(d.deck) << all->front().startpoint << " to " << all->front().endpoint << ": " << why(d.deck);
                const auto [at, fresh] = known.try_emplace(d.deck->text, static_cast<int>(decks.size()));
                both[{number, tree}] = at->second;
                if (!fresh)
                    continue;
                decks.push_back(*d.deck->constraint);
                names.push_back(std::format("c{}", decks.size()));
                const Quantity &q = d.deck->quantities.front();
                what.push_back(std::format("{} {} to {} {}{}", q.from, q.from_rise ? "rise" : "fall", q.to, q.to_rise ? "rise" : "fall", tree ? " with the clock's cells" : ""));
            }
        }
    }
    ASSERT_GT(decks.size(), 6u);
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / std::format("sta_spice_in_place_{}", getpid());
    std::filesystem::create_directories(dir);
    sta::spice::Setup run;
    run.data.simulator = le::StaSpiceSimulator::NGSPICE;
    run.data.time_limit = 600;
    run.command = default_command(run.data.simulator);
    const auto found = measure_constraints(decks, names, run, dir.string(), 4);
    for (std::size_t i = 0; i < decks.size(); ++i)
    {
        EXPECT_TRUE(found[i]) << what[i] << ": " << (found[i] ? "" : found[i].error().text) << "\n" << decks[i].text;
        if (found[i])
            std::cout << std::format("{}: {:.1f} ps, library {:.1f} ps, {} simulations\n", what[i], found[i]->margin / ps, decks[i].value / ps, found[i]->simulations);
    }
    // The clock comes with another slew than STA's, which moves the check a little.
    for (const auto &[key, at] : both)
        if (const auto other = both.find({key.first, 1}); key.second == 0 && other != both.end() && found[at] && found[other->second])
            EXPECT_NEAR(found[at]->margin, found[other->second]->margin, 30 * ps) << what[at];
    std::filesystem::remove_all(dir);
}

// Every arc of the library's cells that have a netlist, on its own.
TEST(SpiceDecks, NgspiceMeasuresEveryArc)
{
    Spiced f;
    le::ext::ReadView view = f.session.read();
    const auto &root = view.root();
    const auto setup = setup_at(root, f.setup, f.corner);
    const auto netlists = CellNetlists::read(setup->cell_netlists);
    ASSERT_TRUE(netlists);
    std::vector<std::pair<std::string, std::string>> texts;
    std::vector<Quantities> wanted;
    const auto &library = *f.libraries->libraries().front();
    for (const auto &cell : library.cells())
        for (const auto &arc : cell.arcs)
        {
            if (!netlists->find(cell.name) || sta::graph::is_check(arc.timing_type))
                continue;
            const Transitions has = transitions(arc);
            for (const int in : {rise, fall})
                for (const int out : {rise, fall})
                    if (has.has[in][out])
                    {
                        const auto deck = arc_deck(root, *setup, *netlists, f.corner, {library, cell, arc, in == rise, out == rise, 0.05 * ns, 5 * ff});
                        const std::string name = std::format("{}_{}", cell.name, texts.size());
                        // The first has no level to measure; the second can't happen.
                        if (arc.timing_type == le::LibertyTimingType::THREE_STATE_DISABLE || (arc.timing_type == le::LibertyTimingType::THREE_STATE_ENABLE && in == fall))
                        {
                            EXPECT_EQ(deck ? "" : deck.error().id, "STA-SPC-010") << name;
                            continue;
                        }
                        ASSERT_TRUE(deck) << name << " " << why(deck);
                        const Thresholds thresholds = Thresholds::of(&library);
                        const auto t = arc_delay(arc, thresholds, in, out, 0.05 * ns, 5 * ff);
                        EXPECT_NEAR(deck->quantities[0].value, t->delay, 1e-20);
                        EXPECT_NEAR(deck->quantities[1].value, 0.6 * t->slew, 1e-20);
                        texts.emplace_back(name, deck->text);
                        wanted.push_back(deck->quantities);
                    }
        }
    ASSERT_GT(texts.size(), 25u);
    if (!has_ngspice())
        GTEST_SKIP() << "ngspice isn't installed";
    const auto measured = simulate(texts);
    for (std::size_t i = 0; i < texts.size(); ++i)
        for (const Quantity &q : wanted[i])
            ASSERT_TRUE(measured[i].contains(q.name)) << texts[i].first << " " << q.name << "\n" << texts[i].second;
}

// Arc decks of the open PDKs that ngspice has models for, against the delays their
// makers characterized: some of the arcs of the smallest cells, at one slew and load.
// Their netlists have no capacitance of wires or junctions, so they are too fast at a
// small load; at a large one they should agree. It takes minutes, so only with
// STA_SPICE=1.
TEST(SpiceDecks, TheOpenPdksArcsInNgspice)
{
    const char *directory = std::getenv("STA_PDK_DIR"), *run = std::getenv("STA_SPICE");
    if (!directory || !run || std::string_view(run) != "1" || !has_ngspice())
        GTEST_SKIP() << "STA_SPICE=1, STA_PDK_DIR and ngspice are needed";
    struct Pdk
    {
        std::string cells, library, netlist;
        std::vector<ModelFile> models;
        double slew; // in the library's terms
        std::vector<double> loads;
        int every;
    };
    const std::string sky = std::string(directory) + "/sky130/sky130A/", gf = std::string(directory) + "/gf180mcu/gf180mcuD/";
    for (const Pdk &pdk : {
             Pdk{sky + "libs.ref/sky130_fd_sc_hd/", "sky130_fd_sc_hd__tt_025C_1v80.lib", "sky130_fd_sc_hd.spice", {{sky + "libs.tech/ngspice/sky130.lib.spice", "tt"}}, 0.0531 * ns, {7.5 * ff, 50 * ff}, 14},
             Pdk{gf + "libs.ref/gf180mcu_fd_sc_mcu7t5v0/",
                 "gf180mcu_fd_sc_mcu7t5v0__tt_025C_5v00.lib",
                 "gf180mcu_fd_sc_mcu7t5v0.spice",
                 {{gf + "libs.tech/ngspice/design.ngspice", std::nullopt}, {gf + "libs.tech/ngspice/sm141064.ngspice", "typical"}},
                 0.328 * ns,
                 {20 * ff, 150 * ff},
                 6},
         })
    {
        if (!std::filesystem::exists(pdk.cells + "lib/" + pdk.library))
            continue;
        SCOPED_TRACE(pdk.library);
        le::Session session;
        le::ext::register_all();
        le::StaCornerId corner;
        std::shared_ptr<const liberty::CompiledLibraries> compiled;
        {
            le::ext::WriteView view = session.write("read");
            const std::vector files{pdk.cells + "lib/" + pdk.library};
            ASSERT_TRUE(liberty::load_libraries(view, liberty::build_files(files), files));
            corner = view.create_sta_corner({.name = "tt"}).value();
            compiled = liberty::CompiledLibraries::compile(view.root(), nullptr, true);
        }
        const auto &library = *compiled->libraries().front();
        sta::spice::Setup setup;
        setup.data.simulator = le::StaSpiceSimulator::NGSPICE;
        setup.data.step = 1 * ps;
        setup.models = pdk.models;
        setup.cell_netlists = {pdk.cells + "spice/" + pdk.netlist};
        const auto netlists = CellNetlists::read(setup.cell_netlists);
        ASSERT_TRUE(netlists) << netlists.error().text;
        const Thresholds thresholds = Thresholds::of(&library);
        le::ext::ReadView view = session.read();
        for (const double load : pdk.loads)
        {
            std::vector<std::pair<std::string, std::string>> texts;
            std::vector<Quantities> wanted;
            std::set<std::string> done; // other whens repeat an arc
            int candidates = 0;
            for (const auto &cell : library.cells())
                for (const auto &arc : cell.arcs)
                    for (const int in : {rise, fall})
                        for (const int out : {rise, fall})
                        {
                            if (!cell.name.ends_with("_1") || sta::graph::is_check(arc.timing_type) || !done.insert(std::format("{} {} {} {} {}", cell.name, arc.from_pin, arc.to_pin, in, out)).second)
                                continue;
                            if (candidates++ % pdk.every != 0) // a sample: reading the models takes ngspice seconds
                                continue;
                            const auto deck = arc_deck(view.root(), setup, *netlists, corner, {library, cell, arc, in == rise, out == rise, thresholds.to_canonical(pdk.slew, in), load});
                            if (!deck)
                            {
                                EXPECT_TRUE(deck.error().id == "STA-SPC-010" || deck.error().id == "STA-SPC-009") << why(deck);
                                continue;
                            }
                            texts.emplace_back(std::format("{}_{}", cell.name, texts.size()), deck->text);
                            wanted.push_back(deck->quantities);
                        }
            ASSERT_GT(texts.size(), 20u);
            const auto measured = simulate(texts);
            for (const int which : {0, 1})
            {
                std::vector<std::pair<double, std::string>> errors;
                for (std::size_t i = 0; i < texts.size(); ++i)
                {
                    const Quantity &q = wanted[i][which];
                    ASSERT_TRUE(measured[i].contains(q.name)) << texts[i].first << " " << q.name << "\n" << texts[i].second;
                    const double v = measured[i].at(q.name);
                    errors.emplace_back(q.value / v - 1, std::format("{}: {} {} to {} {}: STA {:.4g}, SPICE {:.4g}", texts[i].first, q.from, q.from_rise, q.to, q.to_rise, q.value, v));
                }
                std::sort(errors.begin(), errors.end(), [](const auto &a, const auto &b) { return std::abs(a.first) < std::abs(b.first); });
                double sum = 0, total = 0;
                for (const auto &[error, what] : errors)
                {
                    sum += error;
                    total += std::abs(error);
                }
                const double n = static_cast<double>(errors.size());
                std::cout << std::format("{} {:.3g} fF {}: {} arcs, mean {:.2f} %, mean size {:.2f} %, median size {:.2f} %, 95th {:.2f} %, most {:.2f} %\n", pdk.library, load / ff, which ? "slews" : "delays", errors.size(),
                                         100 * sum / n, 100 * total / n, 100 * std::abs(errors[errors.size() / 2].first), 100 * std::abs(errors[errors.size() * 95 / 100].first),
                                         100 * std::abs(errors.back().first));
                if (load == pdk.loads.back())
                    EXPECT_LT(std::abs(errors[errors.size() / 2].first), which ? 0.05 : 0.12);
                for (std::size_t i = errors.size() - 8; i < errors.size(); ++i)
                    std::cout << std::format("  {:.1f} % {}\n", 100 * errors[i].first, errors[i].second);
            }
        }
    }
}
