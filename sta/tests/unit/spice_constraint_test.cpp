// Setup, hold, recovery and removal measured in SPICE (STA-083, plan §5.16.5): the
// search for the smallest margin, with pretend simulators whose answer is known, and
// ngspice where it is installed.

#include "graph/timing_graph.hpp"
#include <le/liberty.hpp>
#include "spice/bisect.hpp"
#include "spice/constraint.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace sta::spice;
    using sta::delaycalc::fall;
    using sta::delaycalc::rise;
    using sta::delaycalc::Thresholds;
    constexpr double ps = 1e-12, ff = 1e-15, ns = 1e-9;

    const std::string spice_dir = (std::filesystem::path(STA_TEST_DATA_DIR) / "spice").string();

    // A library's cells, a corner and a SPICE setup for them.
    struct Cells
    {
        le::Session session;
        std::shared_ptr<const le::liberty::CompiledLibraries> compiled;
        le::StaCornerId corner;
        sta::spice::Setup setup;
        std::optional<CellNetlists> netlists;
        std::filesystem::path directory = std::filesystem::temp_directory_path() /
                                          std::format("sta_spice_constraint_{}_{}", getpid(), ::testing::UnitTest::GetInstance()->current_test_info()->name());

        Cells(const std::string &library, const std::string &netlist, std::vector<ModelFile> models)
        {
            std::filesystem::create_directories(directory);
            le::ext::register_all();
            {
                le::ext::WriteView view = session.write("read");
                const std::vector files{library};
                EXPECT_TRUE(le::liberty::load_libraries(view, le::liberty::build_files(files), files));
                corner = view.create_sta_corner({.name = "tt"}).value();
                compiled = le::liberty::CompiledLibraries::compile(view.root(), nullptr, true);
            }
            setup.data.simulator = le::StaSpiceSimulator::NGSPICE;
            setup.data.time_limit = 600;
            setup.command = default_command(setup.data.simulator);
            setup.models = std::move(models);
            setup.cell_netlists = {netlist};
            auto read = CellNetlists::read(setup.cell_netlists);
            EXPECT_TRUE(read);
            netlists = std::move(*read);
        }
        ~Cells() { std::filesystem::remove_all(directory); }

        const le::liberty::CompiledLibrary &library() const { return *compiled->libraries().front(); }

        // Slews in the library's terms.
        sta::Result<ConstraintDeck> deck(const le::liberty::CompiledCell &cell, const le::liberty::CompiledArc &arc, bool related_rise, bool constrained_rise, double related_slew,
                                         double constrained_slew, double load)
        {
            const Thresholds t = Thresholds::of(&library());
            le::ext::ReadView view = session.read();
            return constraint_deck(view.root(), setup, *netlists, corner,
                                   {library(), cell, arc, related_rise, constrained_rise, t.to_canonical(related_slew, related_rise ? rise : fall),
                                    t.to_canonical(constrained_slew, constrained_rise ? rise : fall), load});
        }
        sta::Result<ConstraintDeck> deck(const char *cell_name, le::LibertyTimingType type, bool related_rise, bool constrained_rise, double related_slew = 0.05 * ns,
                                         double constrained_slew = 0.05 * ns, double load = 5 * ff)
        {
            const auto &cell = *library().cell(cell_name);
            for (const auto &arc : cell.arcs)
                if (arc.timing_type == type)
                    return deck(cell, arc, related_rise, constrained_rise, related_slew, constrained_slew, load);
            return sta::fail("none", cell_name);
        }
        std::vector<sta::Result<Constraint>> measure(const std::vector<ConstraintDeck> &decks, std::vector<std::string> names)
        {
            return measure_constraints(decks, names, setup, directory.string(), 4);
        }

        // A simulator in awk: `body` sees the deck's margin as m.
        void pretend(const std::string &body)
        {
            const std::string script = (directory / "simulator").string();
            std::ofstream(script) << "#!/bin/sh\nawk '/^.param sta_margin=/ { split($0, p, \"=\"); m = p[2] + 0; print \"Measurements for Transient Analysis\"; print \"t_pair = \" m; " << body << " }' \"$1\" > \"$2\"\n";
            std::filesystem::permissions(script, std::filesystem::perms::owner_all);
            setup.command = {script, "%deck", "%log"};
        }
    };

    struct Ours : Cells
    {
        Ours() : Cells((std::filesystem::path(LIBERTY_TEST_DATA_DIR) / "sta_tt_0p9v_nldm.lib").string(), spice_dir + "/cells.sp", {{spice_dir + "/models.lib", "tt"}}) {}
    };

    template <typename T>
    std::string why(const sta::Result<T> &result) { return result ? "" : result.error().id + " " + result.error().text; }

    bool has_ngspice() { return std::system("command -v ngspice > /dev/null 2>&1") == 0; }
    using T = le::LibertyTimingType;
}

TEST(SpiceMarginSearch, FindsAKnownLimit)
{
    for (const double limit : {-40 * ps, -0.1 * ps, 0.0, 31.4 * ps, 99.9 * ps})
    {
        MarginSearch search(100 * ps, -100 * ps, 0.5 * ps);
        EXPECT_EQ(search.next(), 100 * ps) << "with room to spare first";
        while (const auto margin = search.next())
            search.add(*margin >= limit);
        const auto found = search.limit();
        ASSERT_TRUE(found) << why(found);
        EXPECT_GE(*found, limit);
        EXPECT_LE(*found, limit + 0.5 * ps);
        EXPECT_LE(search.tries(), 11) << "the two ends, and nine halvings of 200 ps";
    }
}

TEST(SpiceMarginSearch, WhereThereIsNoLimit)
{
    MarginSearch never(100 * ps, -100 * ps, 0.5 * ps);
    never.add(false);
    EXPECT_FALSE(never.next());
    EXPECT_EQ(why(never.limit()), "STA-SPC-015 it fails with a margin of 1e-10 s already");
    MarginSearch always(100 * ps, -100 * ps, 0.5 * ps);
    always.add(true);
    always.add(true);
    EXPECT_FALSE(always.next());
    EXPECT_EQ(why(always.limit()), "STA-SPC-015 it still passes with a margin of -1e-10 s");
    // Nothing finer than a number can be is asked for.
    MarginSearch endless(1, -1, 0);
    int tries = 0;
    for (; endless.next() && tries < 5000; ++tries)
        endless.add(*endless.next() >= 0.3);
    EXPECT_LT(tries, 100);
    EXPECT_NEAR(*endless.limit(), 0.3, 1e-15);
}

TEST(SpiceMarginSearch, ManyTogether)
{
    std::vector<MarginSearch> searches{{1, -1, 0.01}, {1, -1, 0.5}, {1, -1, 0.01}};
    std::vector<std::size_t> rounds;
    run_searches(searches,
                 [&](std::span<const Try> tries)
                 {
                     rounds.push_back(tries.size());
                     std::vector<sta::Result<bool>> out;
                     for (const Try &t : tries)
                         if (t.search == 2 && rounds.size() == 3)
                             out.push_back(sta::fail("X", "broken"));
                         else
                             out.push_back(t.margin >= 0.25);
                     return out;
                 });
    EXPECT_NEAR(*searches[0].limit(), 0.25, 0.01);
    EXPECT_NEAR(*searches[1].limit(), 0.25, 0.5);
    EXPECT_EQ(why(searches[2].limit()), "X broken");
    EXPECT_EQ(rounds.front(), 3u);
    EXPECT_EQ(rounds.back(), 1u);
}

// The deck around a pretend simulator that captures from a known margin on.
TEST(SpiceConstraint, KnownLimits)
{
    Ours f;
    const auto setup = f.deck("DFF_X1", T::SETUP_RISING, true, true), hold = f.deck("DFF_X1", T::HOLD_RISING, true, false);
    ASSERT_TRUE(setup && hold) << why(setup) << why(hold);
    EXPECT_TRUE(setup->switches);
    EXPECT_TRUE(setup->ends_high);
    EXPECT_FALSE(hold->switches);
    EXPECT_TRUE(hold->ends_high);

    // By the level at the end.
    f.pretend("v = m >= 31.4e-12 ? 0.9 : 0; print \"v_end = \" v; print \"v_least = 0.89\"; print \"v_most = 0.9\"; print \"d_out = 1e-10\"");
    auto found = f.measure({*setup, *hold}, {"setup", "hold"});
    for (const auto &c : found)
    {
        ASSERT_TRUE(c) << why(c);
        EXPECT_GE(c->margin, 31.4 * ps);
        EXPECT_LE(c->margin, 31.9 * ps);
        EXPECT_GT(c->simulations, 5);
    }
    // By a late output: 10 % later than with room to spare. The hold's output stays.
    f.pretend("print \"v_end = 0.9\"; print \"v_least = 0.89\"; print \"v_most = 0.9\"; print \"d_out = \" (m > 2e-11 ? 1.0e-10 : m > 5e-12 ? 1.09e-10 : 1.11e-10)");
    found = f.measure({*setup, *hold}, {"setup", "hold"});
    ASSERT_TRUE(found[0]) << why(found[0]);
    EXPECT_NEAR(found[0]->margin, 5 * ps, 0.5 * ps);
    EXPECT_EQ(found[1].error().id, "STA-SPC-015");
    // By a glitch: a tenth of 0.9 V.
    f.pretend("print \"v_end = 0.9\"; print \"v_least = \" (m > -7e-12 ? 0.82 : 0.8); print \"v_most = 0.9\"; print \"d_out = 1e-10\"");
    found = f.measure({*setup, *hold}, {"setup", "hold"});
    ASSERT_TRUE(found[1]) << why(found[1]);
    EXPECT_NEAR(found[1]->margin, -7 * ps, 0.5 * ps);
    EXPECT_EQ(found[0].error().id, "STA-SPC-015");
    // The setup's own limits.
    f.setup.data.pushout = 0.2;
    f.setup.data.glitch_threshold = 0.05;
    f.setup.data.resolution = 4 * ps;
    const auto loose = f.deck("DFF_X1", T::SETUP_RISING, true, true), tight = f.deck("DFF_X1", T::HOLD_RISING, true, false);
    f.pretend("print \"v_end = 0.9\"; print \"v_least = \" (m > 3e-11 ? 0.88 : 0.82); print \"v_most = 0.9\"; print \"d_out = \" (m > 2e-11 ? 1.0e-10 : m > -2e-11 ? 1.15e-10 : 1.3e-10)");
    found = f.measure({*loose, *tight}, {"setup", "hold"});
    ASSERT_TRUE(found[0] && found[1]);
    EXPECT_NEAR(found[0]->margin, -20 * ps, 4 * ps);
    EXPECT_NEAR(found[1]->margin, 30 * ps, 4 * ps);
}

TEST(SpiceConstraint, SlackWithAMeasuredTime)
{
    const auto slack_with = [](const sta::search::Check &check, double margin)
    {
        ConstraintDeck deck;
        set_slack(deck, check);
        return deck.slack(margin);
    };
    sta::search::Check c{.value = 50 * ps, .arrival = 900 * ps, .required = 950 * ps};
    EXPECT_NEAR(slack_with(c, 30 * ps), 70 * ps, 1e-18);
    EXPECT_NEAR(slack_with(c, 80 * ps), 20 * ps, 1e-18);
    // A latch's borrowing limit: 15 ps away, then 10 ps in the way.
    c.most_credit = 15 * ps;
    EXPECT_NEAR(slack_with(c, 30 * ps), 65 * ps, 1e-18);
    c.credit = 5 * ps;
    EXPECT_NEAR(slack_with(c, 30 * ps), 60 * ps, 1e-18);
    c.credit = c.most_credit = 0;
    c.limited = 10 * ps;
    EXPECT_NEAR(slack_with(c, 30 * ps), 50 * ps, 1e-18);
    EXPECT_NEAR(slack_with(c, 50 * ps), 50 * ps, 1e-18);
    EXPECT_NEAR(slack_with(c, 70 * ps), 40 * ps, 1e-18);
    // With statistical timing, less the deviations: 3 of 5 ps.
    c.sigmas = 3;
    c.arrival_spread.variance = 9 * ps * ps;
    c.clock_spread.variance = 16 * ps * ps;
    EXPECT_NEAR(slack_with(c, c.value), c.slack(), 1e-18);
    EXPECT_NEAR(slack_with(c, 30 * ps), 35 * ps, 1e-18);
    EXPECT_NEAR(slack_with(c, 70 * ps), 25 * ps, 1e-18);
    const sta::search::Check hold{.mm = sta::delaycalc::early, .value = 10 * ps, .arrival = 100 * ps, .required = 60 * ps};
    EXPECT_NEAR(slack_with(hold, 25 * ps), 25 * ps, 1e-18);
}

TEST(SpiceConstraint, WhatGoesWrong)
{
    Ours f;
    const auto deck = f.deck("DFF_X1", T::SETUP_RISING, true, true);
    ASSERT_TRUE(deck);
    const auto measure = [&] { return why(f.measure({*deck}, {"s"}).front()); };
    f.pretend("print \"v_end = 0.9\"");
    // A directory from here; the simulator runs in it.
    f.pretend("v = m >= 0 ? 0.9 : 0; print \"v_end = \" v; print \"v_least = 0\"; print \"v_most = 0.9\"; print \"d_out = 1e-10\"");
    const auto near = measure_constraints(std::span(&*deck, 1), std::vector<std::string>{"near"}, f.setup, std::filesystem::relative(f.directory).string(), 1);
    EXPECT_TRUE(near.front()) << why(near.front());
    f.pretend("print \"v_end = 0.9\"");
    EXPECT_EQ(measure(), "STA-SPC-007 the results don't have the time between the check's edges and the output's voltages");
    f.setup.command = {"false"};
    EXPECT_TRUE(measure().starts_with("STA-SPC-016 the simulation of ")) << measure();
    // The results of the run before aren't taken for this one's.
    f.pretend("print \"v_end = 0.9\"; print \"v_least = 0\"; print \"v_most = 0.9\"; print \"d_out = 1e-10\"");
    EXPECT_TRUE(measure().starts_with("STA-SPC-015 it still passes")) << measure();
    f.setup.command = {"true"};
    EXPECT_TRUE(measure().starts_with("STA-SPC-007 ")) << measure();
    std::filesystem::remove_all(f.directory);
    EXPECT_TRUE(measure().starts_with("STA-SPC-014 can't write ")) << measure();
}

// Every check of the synthetic library's cells that have a netlist, in ngspice.
TEST(SpiceConstraint, EveryCheckInNgspice)
{
    if (!has_ngspice())
        GTEST_SKIP() << "ngspice isn't installed";
    Ours f;
    std::vector<ConstraintDeck> decks;
    std::vector<std::string> names;
    std::map<std::string, std::map<T, double>> limits;
    std::vector<std::pair<std::string, T>> of;
    for (const auto &cell : f.library().cells())
        for (const auto &arc : cell.arcs)
            for (const bool related : {true, false})
                for (const bool constrained : {true, false})
                {
                    if (!sta::graph::is_check(arc.timing_type) || !f.netlists->find(cell.name) ||
                        !arc.table(constrained ? le::LibertyTableKind::RISE_CONSTRAINT : le::LibertyTableKind::FALL_CONSTRAINT))
                        continue;
                    const auto deck = f.deck(cell, arc, related, constrained, 0.05 * ns, 0.05 * ns, 5 * ff);
                    if (!deck)
                    {
                        EXPECT_EQ(deck.error().id, "STA-SPC-010") << why(deck);
                        continue;
                    }
                    const std::string pin = std::format("{} {} {}", cell.name, cell.pins[arc.to_pin].name, constrained ? "rise" : "fall");
                    names.push_back(std::format("c{}", decks.size()));
                    of.emplace_back(pin, arc.timing_type);
                    decks.push_back(*deck);
                }
    ASSERT_GT(decks.size(), 8u);
    const auto found = f.measure(decks, names);
    for (std::size_t i = 0; i < decks.size(); ++i)
    {
        const std::string what = std::format("{} {}", of[i].first, le::to_string(of[i].second));
        EXPECT_TRUE(found[i]) << what << ": " << why(found[i]) << "\n" << decks[i].text;
        if (found[i])
            std::cout << std::format("{}: {:.1f} ps in {} simulations\n", what, found[i]->margin / ps, found[i]->simulations);
    }
}

// A SKY130 register's times in ngspice, beside its library's.
TEST(SpiceConstraint, ASky130RegisterInNgspice)
{
    const char *directory = std::getenv("STA_PDK_DIR"), *run = std::getenv("STA_SPICE");
    if (!directory || !run || std::string_view(run) != "1" || !has_ngspice())
        GTEST_SKIP() << "STA_SPICE=1, STA_PDK_DIR and ngspice are needed";
    const std::string library = std::string(directory) + "/sky130/sky130A/libs.ref/sky130_fd_sc_hd/lib/sky130_fd_sc_hd__tt_025C_1v80.lib", extracted = std::string(directory) + "/sky130-extracted/";
    if (!std::filesystem::exists(library) || !std::filesystem::exists(extracted))
        GTEST_SKIP() << "no sky130 or no sky130-extracted in " << directory;
    Cells f(library, extracted + "cells.spice", {{extracted + "models.spice", "tt"}});
    std::vector<ConstraintDeck> decks;
    std::vector<std::string> names;
    for (const T type : {T::SETUP_RISING, T::HOLD_RISING})
        for (const bool rises : {true, false})
        {
            const auto deck = f.deck("sky130_fd_sc_hd__dfxtp_1", type, true, rises, 0.05 * ns, 0.05 * ns, 5 * ff);
            ASSERT_TRUE(deck) << why(deck);
            names.push_back(std::format("{}_{}", le::to_string(type), rises ? "rise" : "fall"));
            decks.push_back(*deck);
        }
    const auto found = f.measure(decks, names);
    for (std::size_t i = 0; i < decks.size(); ++i)
    {
        ASSERT_TRUE(found[i]) << names[i] << ": " << why(found[i]);
        std::cout << std::format("{}: {:.1f} ps, library {:.1f} ps, {} simulations\n", names[i], found[i]->margin / ps, decks[i].value / ps, found[i]->simulations);
        EXPECT_NEAR(found[i]->margin, decks[i].value, 60 * ps) << names[i];
    }
}
