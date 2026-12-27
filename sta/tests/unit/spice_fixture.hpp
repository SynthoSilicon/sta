#pragma once
// A small design with a gated clock, whose library has transistor netlists of our own
// (tests/data/spice), and its SPICE decks.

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
#include <regex>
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

    [[maybe_unused]] std::string file_text(const std::filesystem::path &file)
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

    // The synthetic library, but for TBUF_X1: its EN is high to drive, as its three_state
    // function says, while the library's timing_sense says the opposite.
    inline std::string library_with_enables()
    {
        std::string text = file_text(liberty_data_dir / "sta_tt_0p9v_nldm.lib");
        for (const auto &[type, sense] : {std::pair("three_state_enable", "positive_unate"), std::pair("three_state_disable", "negative_unate")})
            text = std::regex_replace(text, std::regex(std::format("timing_sense : \\w+;(\\s+timing_type : {};)", type)), std::format("timing_sense : {};$1", sense));
        return text;
    }

    struct Spiced : Clocks
    {
        le::StaSpiceSetupId setup;
        le::StaCornerId corner;
        le::RcCornerId rc_corner;

        explicit Spiced(const std::string &design = "spiced", const std::string &text = gated) : Clocks(design, text, {library_with_enables()})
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

    [[maybe_unused]] std::string why(const sta::Result<Deck> &deck) { return deck ? "" : deck.error().id + " " + deck.error().text; }

    // A deck without this computer's directories.
    [[maybe_unused]] std::string portable(std::string text)
    {
        for (std::size_t at; (at = text.find(spice_dir)) != std::string::npos;)
            text.replace(at, spice_dir.size(), "DATA");
        return text;
    }

    [[maybe_unused]] bool has_ngspice() { return std::system("command -v ngspice > /dev/null 2>&1") == 0; }

    // Runs decks in ngspice, and gives each one's measurements.
    [[maybe_unused]] std::vector<std::map<std::string, double>> simulate(const std::vector<std::pair<std::string, std::string>> &decks, const std::string &options = {})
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
