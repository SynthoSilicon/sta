// The RC corners a StaCorner is timed with (plan §5.5, §5.6.4): early and late
// ones by name (or one for both), the only one by default, and the errors for a name that
// doesn't exist and for a choice left open between several.

#include "engine/engine.hpp"
#include "model/scenario.hpp"

#include "sdc_fixture.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <unistd.h>

#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace
{
    using namespace sta::delaycalc;

    constexpr double ns = 1e-9, pf = 1e-12, ff = 1e-15;
    // INV_X1's input capacitance and rising delay in the synthetic library.
    constexpr double inv1_a = 2 * ff;
    double inv1_rise(double slew, double load) { return (0.023 + 0.21 * slew / ns + 2.1 * load / pf) * ns; }

    void expect_near(double actual, double expected) { EXPECT_NEAR(actual, expected, std::abs(expected) * 1e-9 + 1e-21); }

    using Name = std::optional<std::string>;

    // The chain design with a mode, and as many RC corners as a test extracts,
    // each giving net n1 (u1/Z to u2/A) its own wire capacitance.
    struct RcCorners : sta::test::SdcFixture
    {
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);

        RcCorners() : SdcFixture("chain") { EXPECT_TRUE(run("set_input_transition 0.08 [get_ports in]")); }

        le::RcCornerId extract(const std::string &name, double capacitance)
        {
            le::ext::WriteView view = session.write("extract");
            const auto corner = view.create_rc_corner({.name = name});
            EXPECT_TRUE(corner) << corner.error();
            // One node: a lumped wire, so delays are the library's closed form.
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t node = rc.add_node();
            rc.add_pin(node, netlist->pin_occurrence(netlist->find_pin("u1/Z")));
            rc.add_pin(node, netlist->pin_occurrence(netlist->find_pin("u2/A")));
            rc.add_capacitor(node, capacitance);
            EXPECT_TRUE(rc.create(view, *corner, netlist->net_occurrence(netlist->find_net("n1")), "mock"));
            return *corner;
        }

        // A scenario and a StaCorner of the same name.
        le::StaScenarioId scenario(const std::string &name, Name early, Name late, Name both = {})
        {
            le::ext::WriteView view = session.write("scenario");
            auto data = sta::model::default_corner(name);
            data.rc_corner = std::move(both);
            data.rc_corner_early = std::move(early);
            data.rc_corner_late = std::move(late);
            const auto corner = view.create_sta_corner(data);
            EXPECT_TRUE(corner) << corner.error();
            const auto made = view.create_sta_scenario(sta::model::default_scenario(name, mode, *corner));
            EXPECT_TRUE(made) << made.error();
            return *made;
        }

        void update(std::string_view corner, const le::StaCornerChanges &changes)
        {
            le::ext::WriteView view = session.write("update");
            const auto done = view.update_sta_corner(*sta::model::find_corner(view.root(), corner), changes);
            EXPECT_TRUE(done) << done.error();
        }

        sta::Result<std::shared_ptr<const DelayCalc>> calc(le::StaScenarioId id)
        {
            le::ext::ReadView view = session.read();
            return engine->delay_calc(view, id);
        }

        // n1's wire capacitances, early and late, are these (in fF).
        void expect_wires(le::StaScenarioId id, double early_ff, double late_ff)
        {
            const auto dc = calc(id);
            ASSERT_TRUE(dc) << dc.error().text;
            const auto n1 = netlist->find_net("n1");
            const auto driver = (*dc)->graph().vertex(netlist->find_pin("u1/Z"));
            for (int mm : {early, late})
            {
                const double wire = (mm == early ? early_ff : late_ff) * ff;
                expect_near((*dc)->wire_capacitance(n1, mm, rise), wire);
                expect_near((*dc)->load(driver, mm, rise), wire + inv1_a);
                EXPECT_EQ((*dc)->has_rc(n1, mm), wire > 0);
            }
        }

        std::string calc_error(le::StaScenarioId id)
        {
            const auto dc = calc(id);
            return dc ? "" : dc.error().id + ": " + dc.error().text;
        }

        std::string report()
        {
            le::ext::ReadView view = session.read();
            return sta::model::report_scenarios(view.root());
        }

        std::optional<std::string> rc_source()
        {
            le::ext::ReadView view = session.read();
            return engine->rc_source(view, view.root().get_net_by_name(schematic, "n1"));
        }
    };

    bool contains(const std::string &text, std::string_view part) { return text.find(part) != std::string::npos; }
}

// Early analysis reads the early RC corner, late analysis the late one.
TEST(RcCorner, EarlyAndLateLoadsDiffer)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    f.extract("cworst", 8 * ff);
    const auto s = f.scenario("c", "cbest", "cworst");
    f.expect_wires(s, 3, 8);
    const auto dc = *f.calc(s);
    const auto &g = dc->graph();
    sta::graph::EdgeId arc = sta::graph::none;
    g.for_each_out(g.vertex(f.netlist->find_pin("u1/A")), [&](sta::graph::EdgeId e) { arc = e; });
    ASSERT_NE(arc, sta::graph::none);
    expect_near(dc->edge(arc).delay[early][fall][rise], inv1_rise(0.06 * ns, 3 * ff + inv1_a));
    expect_near(dc->edge(arc).delay[late][fall][rise], inv1_rise(0.06 * ns, 8 * ff + inv1_a));
    EXPECT_TRUE(contains(f.report(), "; RC corners early cbest, late cworst\n")) << f.report();
}

TEST(RcCorner, ScenariosReadTheirOwn)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    f.extract("cworst", 8 * ff);
    const auto fast = f.scenario("fast", "cbest", "cbest"), slow = f.scenario("slow", "cworst", "cworst");
    f.expect_wires(fast, 3, 3);
    f.expect_wires(slow, 8, 8);
    f.expect_wires(fast, 3, 3);
}

// rc_corner is for both early and late analysis.
TEST(RcCorner, OneForBoth)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    f.extract("cworst", 8 * ff);
    const auto s = f.scenario("c", {}, {}, "cworst");
    f.expect_wires(s, 8, 8);
    EXPECT_EQ(f.rc_source(), "parasitics:mock");
    EXPECT_TRUE(contains(f.report(), "; RC corners early cworst, late cworst\n")) << f.report();
    f.update("c", {.rc_corner = "cbest"});
    f.expect_wires(s, 3, 3);
    ASSERT_TRUE(f.session.write().undo());
    f.expect_wires(s, 8, 8);
    // To one for each, and back.
    le::StaCornerChanges split{.rc_corner_early = "cbest", .rc_corner_late = "cworst"};
    split.clear_rc_corner = true;
    f.update("c", split);
    f.expect_wires(s, 3, 8);
    le::StaCornerChanges join{.rc_corner = "cbest"};
    join.clear_rc_corner_early = true;
    join.clear_rc_corner_late = true;
    f.update("c", join);
    f.expect_wires(s, 3, 3);
    f.update("c", {.rc_corner = "nope"});
    EXPECT_TRUE(f.calc_error(s).starts_with("STA-SCN-008: corner c ")) << f.calc_error(s);
    EXPECT_TRUE(contains(f.report(), "; RC corners early nope (doesn't exist), late nope (doesn't exist)\n")) << f.report();
}

// rc_corner with one for a side is refused, however it comes about, and
// changes nothing.
TEST(RcCorner, OneForBothExcludesOthers)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    f.extract("cworst", 8 * ff);
    const auto s = f.scenario("c", {}, {}, "cworst");
    const auto split = f.scenario("split", "cbest", "cworst");
    const auto refused = [&](std::string_view corner, const le::StaCornerChanges &changes, std::string_view field)
    {
        le::ext::WriteView view = f.session.write("refused");
        const auto done = view.update_sta_corner(*sta::model::find_corner(view.root(), corner), changes);
        ASSERT_FALSE(done);
        EXPECT_TRUE(contains(done.error(), "STA-SCN-011")) << done.error();
        EXPECT_TRUE(contains(done.error(), field)) << done.error();
        view.fail();
    };
    refused("c", {.rc_corner_early = "cbest"}, "with rc_corner_early");
    refused("c", {.rc_corner_late = "cbest"}, "with rc_corner_late");
    refused("split", {.rc_corner = "cbest"}, "with rc_corner_early");
    le::StaCornerChanges half{.rc_corner = "cbest"};
    half.clear_rc_corner_early = true;
    refused("split", half, "with rc_corner_late");
    f.expect_wires(s, 8, 8);
    f.expect_wires(split, 3, 8);
    le::ext::WriteView view = f.session.write("create");
    for (const bool late : {false, true})
    {
        auto data = sta::model::default_corner("both");
        data.rc_corner = "cbest";
        (late ? data.rc_corner_late : data.rc_corner_early) = "cworst";
        const auto made = view.create_sta_corner(data);
        ASSERT_FALSE(made);
        EXPECT_TRUE(contains(made.error(), "STA-SCN-011")) << made.error();
    }
}

// The names are saved, though the RC corners aren't.
TEST(RcCorner, NamesAreSaved)
{
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_rc_corner_{}.led", getpid());
    {
        RcCorners f;
        f.scenario("one", {}, {}, "typ");
        f.scenario("split", "cbest", "cworst");
        ASSERT_TRUE(f.session.write().write_db(path.string()).has_value());
    }
    le::Session reopened;
    const auto read = reopened.write().read_db(path.string());
    std::filesystem::remove(path);
    ASSERT_TRUE(read) << read.error();
    const le::ext::ReadView view = reopened.read();
    const auto &one = *view.root().get_sta_corner(*sta::model::find_corner(view.root(), "one"));
    EXPECT_EQ(one.rc_corner, "typ");
    EXPECT_FALSE(one.rc_corner_early || one.rc_corner_late);
    const auto &split = *view.root().get_sta_corner(*sta::model::find_corner(view.root(), "split"));
    EXPECT_FALSE(split.rc_corner);
    EXPECT_EQ(split.rc_corner_early, "cbest");
    EXPECT_EQ(split.rc_corner_late, "cworst");
}

// Each change after a calculation shows in the next one.
TEST(RcCorner, ChangesAfterACalculation)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    const auto s = f.scenario("c", {}, {});
    f.expect_wires(s, 3, 3);
    // A second RC corner leaves the choice open.
    const le::RcCornerId worst = f.extract("cworst", 8 * ff);
    EXPECT_TRUE(f.calc_error(s).starts_with("STA-SCN-010")) << f.calc_error(s);
    f.update("c", {.rc_corner_early = "cbest"});
    f.expect_wires(s, 3, 3);
    f.update("c", {.rc_corner_late = "cworst"});
    f.expect_wires(s, 3, 8);
    f.update("c", {.rc_corner_early = "cworst"});
    f.expect_wires(s, 8, 8);
    f.update("c", {.rc_corner_late = "cbest"});
    f.expect_wires(s, 8, 3);
    ASSERT_TRUE(f.session.write().undo());
    f.expect_wires(s, 8, 8);
    {
        le::ext::WriteView view = f.session.write("rename");
        le::RcCornerChanges changes;
        changes.name = "cmax";
        ASSERT_TRUE(view.update_rc_corner(worst, changes));
    }
    EXPECT_TRUE(f.calc_error(s).starts_with("STA-SCN-008")) << f.calc_error(s);
    {
        le::ext::WriteView view = f.session.write("delete");
        ASSERT_TRUE(view.delete_rc_corner(worst));
    }
    le::StaCornerChanges unset;
    unset.clear_rc_corner_early = true;
    unset.clear_rc_corner_late = true;
    f.update("c", unset);
    f.expect_wires(s, 3, 3);
}

// No RC corner: pin loads only. An unset name uses the only one.
TEST(RcCorner, NoneAndOnlyOne)
{
    RcCorners f;
    const auto s = f.scenario("c", {}, {});
    f.expect_wires(s, 0, 0);
    EXPECT_EQ(f.rc_source(), "none");
    EXPECT_TRUE(contains(f.report(), "; RC corners early none, late none\n")) << f.report();
    f.extract("typ", 5 * ff);
    f.expect_wires(s, 5, 5);
    EXPECT_EQ(f.rc_source(), "parasitics:mock");
    EXPECT_TRUE(contains(f.report(), "; RC corners early typ (the only one), late typ (the only one)\n")) << f.report();
}

// Several, and neither named: an error naming the corner, the field and the
// RC corners to choose from, not timing without RC.
TEST(RcCorner, SeveralWithNeitherNamed)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    f.extract("cworst", 8 * ff);
    const auto s = f.scenario("c", {}, {});
    const auto error = f.calc_error(s);
    EXPECT_TRUE(error.starts_with("STA-SCN-010: corner c ")) << error;
    EXPECT_TRUE(contains(error, "doesn't set rc_corner (or rc_corner_early and rc_corner_late),")) << error;
    EXPECT_TRUE(contains(error, "cbest cworst")) << error;
    {
        le::ext::ReadView view = f.session.read();
        const auto clocks = f.engine->clock_arrivals(view, s);
        ASSERT_FALSE(clocks);
        EXPECT_EQ(clocks.error().id, "STA-SCN-010");
        const auto corner = *view.root().get_sta_corner(*sta::model::find_corner(view.root(), "c"));
        const auto late_corner = sta::model::rc_corner(view.root(), corner, true);
        ASSERT_FALSE(late_corner);
        EXPECT_TRUE(contains(late_corner.error().text, "rc_corner_late")) << late_corner.error().text;
    }
    // The net has RC, so "none" would be wrong.
    EXPECT_EQ(f.rc_source(), std::nullopt);
    EXPECT_TRUE(contains(f.report(), "; RC corners early ambiguous (cbest cworst), late ambiguous (cbest cworst)\n")) << f.report();
}

// Late doesn't stand in for early: the early side is still open.
TEST(RcCorner, SeveralWithOnlyLateNamed)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    f.extract("cworst", 8 * ff);
    const auto s = f.scenario("c", {}, "cworst");
    const auto error = f.calc_error(s);
    EXPECT_TRUE(error.starts_with("STA-SCN-010: corner c ")) << error;
    EXPECT_TRUE(contains(error, "doesn't set rc_corner_early,")) << error;
    EXPECT_EQ(f.rc_source(), "parasitics:mock");
    EXPECT_TRUE(contains(f.report(), "; RC corners early ambiguous (cbest cworst), late cworst\n")) << f.report();
}

// Early does stand in for late.
TEST(RcCorner, SeveralWithOnlyEarlyNamed)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    f.extract("cworst", 8 * ff);
    const auto s = f.scenario("c", "cworst", {});
    f.expect_wires(s, 8, 8);
    EXPECT_TRUE(contains(f.report(), "; RC corners early cworst, late cworst\n")) << f.report();
}

TEST(RcCorner, NameThatDoesNotExist)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    const auto s = f.scenario("c", "cbest", "nope");
    const auto error = f.calc_error(s);
    EXPECT_TRUE(error.starts_with("STA-SCN-008: corner c ")) << error;
    EXPECT_TRUE(contains(error, "nope")) << error;
    EXPECT_EQ(f.rc_source(), std::nullopt);
    EXPECT_TRUE(contains(f.report(), "; RC corners early cbest, late nope (doesn't exist)\n")) << f.report();
}

// With no scenario, timing makes the default ones: a `default` corner made
// beforehand is used, so it can name the RC corners.
TEST(RcCorner, DefaultCorner)
{
    RcCorners f;
    f.extract("cbest", 3 * ff);
    EXPECT_EQ(f.rc_source(), "parasitics:mock");
    f.extract("cworst", 8 * ff);
    EXPECT_EQ(f.rc_source(), std::nullopt);
    le::StaScenarioId s;
    {
        le::ext::WriteView view = f.session.write("default");
        auto data = sta::model::default_corner("default");
        data.rc_corner_early = "cbest";
        data.rc_corner_late = "cworst";
        ASSERT_TRUE(view.create_sta_corner(data));
    }
    EXPECT_EQ(f.rc_source(), "parasitics:mock");
    {
        le::ext::WriteView view = f.session.write("scenarios");
        s = sta::model::ensure_scenarios(view)->front();
    }
    f.expect_wires(s, 3, 8);
}
