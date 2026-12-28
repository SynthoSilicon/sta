// Crosstalk in a scenario's timing (STA-122): deltas on net edges from the
// neighbours' coupling, the passes until they settle, and what turns them on
// and off.

#include "model/analysis.hpp"
#include "report/crosstalk.hpp"
#include "report/delay_calculation.hpp"
#include "report/paths.hpp"
#include "rows_fixture.hpp"
#include "si/crosstalk.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <functional>
#include <set>

using namespace sta;
using namespace sta::test;
using namespace sta::si;
using sta::graph::EdgeId;
using sta::graph::VertexId;

namespace
{
    bool none(const CrosstalkDelta &d)
    {
        return std::ranges::all_of(std::span(&d.delay[0][0], 4), [](double x) { return x == 0; }) &&
               std::ranges::all_of(std::span(&d.slew[0][0], 4), [](double x) { return x == 0; });
    }
}

TEST(Crosstalk, LaterAndEarlier)
{
    Rows f;
    const auto quiet = f.delays();
    EXPECT_FALSE(quiet->crosstalk_ptr());
    const double before[2][2] = {{f.arrival("ya", early, rise), f.arrival("ya", early, fall)}, {f.arrival("ya", late, rise), f.arrival("ya", late, fall)}};
    f.option("crosstalk", "1");
    const auto noisy = f.delays();
    for (const char *to : {"u2/A", "w2/A"})
    {
        const EdgeId e = Rows::edge(*noisy, to);
        const CrosstalkDelta d = f.delta(to);
        for (int rf : {rise, fall})
        {
            EXPECT_GT(d.delay[late][rf], 1e-12);
            EXPECT_LT(d.delay[early][rf], -1e-12);
            EXPECT_GE(d.slew[late][rf], 0);
            EXPECT_LE(d.slew[early][rf], 0);
            for (int mm : {early, late})
                EXPECT_NEAR(noisy->edge(e).delay[mm][rf][rf], quiet->edge(e).delay[mm][rf][rf] + d.delay[mm][rf], 1e-18);
        }
        // Cells have none.
        EXPECT_FALSE(noisy->crosstalk(noisy->graph().in_edges(noisy->graph().edges()[e].from).front()));
    }
    for (int rf : {rise, fall})
    {
        EXPECT_LT(f.arrival("ya", early, rf), before[early][rf]);
        EXPECT_GT(f.arrival("ya", late, rf), before[late][rf]);
    }
    f.option("crosstalk", "0");
    for (int mm : {early, late})
        for (int rf : {rise, fall})
            EXPECT_EQ(f.arrival("ya", mm, rf), before[mm][rf]);
    EXPECT_EQ(f.engine->worked(f.scenario).passes, 0);
}

// Neighbours that switch at other times do nothing, unless told to be at any time.
TEST(Crosstalk, OnlyWhenBothMaySwitch)
{
    Rows f;
    f.option("crosstalk", "1");
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.at(1, 3);
    EXPECT_TRUE(none(f.delta("u2/A")));
    f.option("crosstalk_any_time", "1");
    EXPECT_FALSE(none(f.delta("u2/A")));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_TRUE(none(f.delta("u2/A")));
    // A whole number of periods later is the same time.
    f.at(1, 11);
    EXPECT_FALSE(none(f.delta("u2/A")));
}

// A scenario can have crosstalk alone, and what the user excludes is left out one way.
TEST(Crosstalk, ScenarioAndExclusions)
{
    Rows f;
    {
        le::ext::WriteView view = f.session.write("scenario");
        ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.crosstalk = true}));
    }
    const CrosstalkDelta all = f.delta("u2/A");
    EXPECT_FALSE(none(all));
    const auto net = [&](const char *name) { return std::vector{f.netlist->net_occurrence(f.netlist->find_net(name))}; };
    ASSERT_TRUE(f.session.write("exclusion").create_sta_crosstalk_ignore({.scenario = f.scenario, .nets = net("v"), .neighbours = net("g")}));
    EXPECT_TRUE(none(f.delta("u2/A")));
    EXPECT_FALSE(none(f.delta("w2/A")));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(f.delta("u2/A").delay[late][rise], all.delay[late][rise]);
}

// By whether the neighbour is a small one.
class CrosstalkFollows : public testing::TestWithParam<bool>
{
};
INSTANTIATE_TEST_SUITE_P(Neighbour, CrosstalkFollows, testing::Bool(), [](const auto &info) { return info.param ? "Small" : "Large"; });

// A read after a change to one thing a kept delta depends on, its undo and its
// redo gives what a new engine gives, and not what was there before.
TEST_P(CrosstalkFollows, EachDependency)
{
    // The same cells at a higher voltage.
    std::string high = sized_library("high", "X5", 1);
    const std::string supply = "voltage_map (VDD, 0.9)";
    ASSERT_TRUE(high.contains(supply));
    high.replace(high.find(supply), supply.size(), "voltage_map (VDD, 1.2)");
    Rows f(true, {sized_library("strong", "X4", 0.6), sized_library("other", "X3", 1, 30), high});
    f.option("inc_full_threshold", "1");
    f.option("crosstalk", "1");
    // One small neighbour counts for a third of its coupling.
    f.option("crosstalk_small_chance", "0.01");
    f.option("crosstalk_min_share", GetParam() ? "0.6" : "0.03");
    f.wire("v", "u1/Z", "u2/A", f.neighbour, 6, 400, 2);
    // The same time, as long as the period is 10.
    f.at(1, 11);
    const auto see = [&]
    {
        const CrosstalkDelta d = f.delta("u2/A");
        const auto fresh = [&]
        {
            const le::ext::ReadView view = f.session.read();
            sta::Engine engine(f.ctx.other("liberty").value());
            const auto timed = engine.delay_calc(view, f.scenario);
            EXPECT_TRUE(timed) << (timed ? "" : timed.error().text);
            const CrosstalkDelta *found = (*timed)->crosstalk(Rows::edge(**timed, "u2/A"));
            return found ? *found : CrosstalkDelta{};
        }();
        std::vector<double> out, expected;
        for (int mm : {early, late})
            for (int rf : {rise, fall})
            {
                out.insert(out.end(), {d.delay[mm][rf], d.slew[mm][rf]});
                expected.insert(expected.end(), {fresh.delay[mm][rf], fresh.slew[mm][rf]});
            }
        EXPECT_EQ(out, expected);
        return out;
    };
    const std::vector<double> base = see();
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = see();
        EXPECT_NE(changed, base);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(see(), base);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_EQ(see(), changed);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(see(), base);
    };
    const auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    const auto option = [&](const char *name, const char *value) { return [&f, name, value] { f.option(name, value); }; };
    follows("the net's RC", [&] { f.wire("v", "u1/Z", "u2/A", f.neighbour, 6, 700, 2); });
    follows("its coupling", [&] { f.wire("v", "u1/Z", "u2/A", f.neighbour, 9, 400, 2); });
    follows("the neighbour's RC", [&] { f.wire("g", "w1/Z", "w2/A", {}, 0, 3000); });
    follows("the RC corner's scales",
            [&]
            {
                le::ext::WriteView view = f.session.write("scale");
                ASSERT_TRUE(view.update_rc_corner(f.corner, {.coupling_scale = 1.5}));
            });
    follows("the slew at the net's driver", sdc("set_input_transition 0.2 [get_ports a]"));
    follows("the slew at the neighbour's driver", sdc("set_input_transition 0.2 [get_ports b]"));
    follows("the net's load", sdc("set_load 0.03 [get_nets v]"));
    follows("the neighbour's load", sdc("set_load 0.03 [get_nets g]"));
    follows("when the net switches", sdc("set_input_delay 3 -clock c [get_ports a]"));
    follows("when the neighbour switches", sdc("set_input_delay 13 -clock c [get_ports b]"));
    follows("the period", sdc("create_clock -name c -period 12"));
    follows("the net's driver's size", [&] { f.swap("u1", "INV_X4"); });
    follows("its receiver's size", [&] { f.swap("u2", "INV_X4"); });
    follows("its receiver's thresholds", [&] { f.swap("u2", "INV_X3"); });
    follows("the net's supply", [&] { f.swap("u1", "INV_X5"); });
    follows("the neighbour's driver's size", [&] { f.swap("w1", "INV_X4"); });
    follows("the neighbour's receiver's size", [&] { f.swap("w2", "INV_X4"); });
    follows("the neighbour's supply", [&] { f.swap("w1", "INV_X5"); });
    follows("a constant neighbour", sdc("set_case_analysis 0 [get_ports b]"));
    follows("an exclusion",
            [&]
            {
                const auto net = [&](const char *name) { return std::vector{f.netlist->net_occurrence(f.netlist->find_net(name))}; };
                ASSERT_TRUE(f.session.write("exclusion").create_sta_crosstalk_ignore({.scenario = f.scenario, .nets = net("v"), .neighbours = net("g")}));
            });
    follows("crosstalk", option("crosstalk", "0"));
    follows("crosstalk_min_share", option("crosstalk_min_share", GetParam() ? "0.03" : "0.6"));
    if (GetParam())
        follows("crosstalk_small_chance", option("crosstalk_small_chance", "0.02"));
    f.at(1, 13);
    const std::vector<double> apart = see();
    f.option("crosstalk_any_time", "1");
    EXPECT_NE(see(), apart);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(see(), apart);
}

// A net's neighbour can go and come back without a change to the net's own RC.
TEST(Crosstalk, NeighbourWithoutRc)
{
    Rows f;
    f.option("crosstalk", "1");
    const CrosstalkDelta all = f.delta("u2/A");
    EXPECT_FALSE(none(all));
    {
        le::ext::WriteView view = f.session.write("delete");
        const auto objects = view.root().get_rc_corner_net_parasitics(f.corner);
        const auto g = std::ranges::find_if(objects, [&](le::NetParasiticsId id)
                                            { return view.root().get_net_parasitics(id)->net == f.netlist->net_occurrence(f.netlist->find_net("g")); });
        ASSERT_NE(g, objects.end());
        ASSERT_TRUE(view.delete_net_parasitics(*g));
    }
    EXPECT_TRUE(none(f.delta("u2/A")));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(f.delta("u2/A").delay[late][rise], all.delay[late][rise]);
}

// A net's coupling to an older extraction of its neighbour is still one to that net.
TEST(Crosstalk, NeighbourExtractedTwice)
{
    Rows f;
    f.option("crosstalk", "1");
    f.wire("g", "w1/Z", "w2/A", {}, 0);
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.at(1, 3);
    EXPECT_TRUE(none(f.delta("u2/A")));
    f.at(1, 1);
    EXPECT_FALSE(none(f.delta("u2/A")));
}

// Constants and clocks that are never both there.
TEST(Crosstalk, NeighboursThatNeverSwitchTogether)
{
    Rows f;
    f.option("crosstalk", "1");
    f.sdc({"set_case_analysis 0 [get_ports b]"});
    EXPECT_TRUE(none(f.delta("u2/A")));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.sdc({"create_clock -name d -period 7", "set_input_delay 1 -clock d [get_ports b]"});
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.sdc({"set_clock_groups -logically_exclusive -group c -group d"});
    EXPECT_FALSE(none(f.delta("u2/A")));
    f.sdc({"set_clock_groups -physically_exclusive -group c -group d"});
    EXPECT_TRUE(none(f.delta("u2/A")));
}

// Before routing an estimate gives a coupling total: every neighbour at once, at any time.
TEST(Crosstalk, UnknownNeighbours)
{
    Rows f(false);
    f.option("crosstalk", "1");
    f.at(1, 3);
    const CrosstalkDelta d = f.delta("u2/A");
    EXPECT_GT(d.delay[late][rise], 0);
    EXPECT_LT(d.delay[early][rise], 0);
    EXPECT_TRUE(none(f.delta("w2/A")));
}

// The coupling factor stands in for crosstalk, so it doesn't count with it.
TEST(Crosstalk, CouplingFactorOnlyWithout)
{
    Rows f;
    const double plain = f.arrival("ya", late, rise);
    f.option("coupling_cap_factor", "2");
    EXPECT_GT(f.arrival("ya", late, rise), plain);
    f.option("crosstalk", "1");
    const double with = f.arrival("ya", late, rise);
    f.option("coupling_cap_factor", "1");
    EXPECT_EQ(f.arrival("ya", late, rise), with);
}

// set_timing_derate: -static leaves the deltas alone and -dynamic is theirs.
TEST(Crosstalk, Derates)
{
    Rows f;
    f.option("crosstalk", "1");
    const auto delay = [&](PathUse use = PathUse::data)
    {
        const auto a = f.data();
        const DelayCalc &d = *a->clocks().delays_ptr();
        const EdgeId e = Rows::edge(d, "u2/A");
        return std::pair(a->clocks().derates().delay(d, e, late, rise, rise, use), a->clocks().derates().crosstalk(d, e, late, rise, use));
    };
    const auto [all, noise] = delay();
    ASSERT_GT(noise, 0);
    const double still = all - noise;
    // Without derates: these move the neighbour too, and with it the noise.
    const auto raw = [&]
    {
        const auto d = f.delays();
        return d->crosstalk(Rows::edge(*d, "u2/A"))->delay[late][rise];
    };
    f.sdc({"set_timing_derate -late -dynamic 2"});
    EXPECT_NEAR(delay().first, still + 2 * raw(), 1e-18);
    EXPECT_NEAR(delay().second, 2 * raw(), 1e-18);
    f.sdc({"set_timing_derate -late -static 1.5"});
    EXPECT_NEAR(delay().first, 1.5 * still + 2 * raw(), 1e-18);
    STA_DELETE(f, derate, derates, all_objects);
    f.sdc({"set_timing_derate -late 1.5"});
    EXPECT_NEAR(delay().first, 1.5 * (still + raw()), 1e-18);
    EXPECT_NEAR(delay().second, 1.5 * raw(), 1e-18);
}

// Each pass starts from the last one's windows, until nothing moves.
TEST(Crosstalk, PassesUntilSettled)
{
    Rows f;
    f.option("crosstalk", "1");
    f.option("crosstalk_passes", "1");
    f.data();
    EXPECT_EQ(f.engine->worked(f.scenario).passes, 1);
    f.option("crosstalk_passes", "50");
    const double settled = f.arrival("ya", late, rise);
    const int passes = f.engine->worked(f.scenario).passes;
    EXPECT_GE(passes, 2);
    EXPECT_LT(passes, 20);
    f.option("crosstalk_passes", std::to_string(passes).c_str());
    EXPECT_EQ(f.arrival("ya", late, rise), settled);
    // No coupling that counts: the first pass changes nothing, so it is the last.
    f.option("crosstalk_min_share", "1");
    f.option("crosstalk_small_chance", "0");
    f.data();
    EXPECT_EQ(f.engine->worked(f.scenario).passes, 1);
}

// Neighbours below crosstalk_min_share are one together: as strong as a neighbour with as much of their
// coupling as counts by chance. No number of large ones is too many.
TEST(Crosstalk, SmallNeighbours)
{
    const std::vector<double> many(24, 0.25);
    const auto delay = [](Rows &f, int mm) { return std::abs(f.delta("u2/A").delay[mm][rise]); };
    Crowd small(many);
    for (const int mm : {early, late})
    {
        SCOPED_TRACE(mm);
        const double by_chance = delay(small, mm);
        small.option("crosstalk_small_chance", "0");
        EXPECT_EQ(delay(small, mm), 0);
        small.option("crosstalk_small_chance", "1");
        const double all = delay(small, mm);
        // Each on its own, all at the worst time.
        small.option("crosstalk_min_share", "0");
        const double each = delay(small, mm);
        EXPECT_NEAR(all, each, 0.01 * each);
        small.option("crosstalk_small_chance", "0.1");
        EXPECT_EQ(delay(small, mm), each);
        small.option("crosstalk_min_share", "0.03");
        EXPECT_EQ(delay(small, mm), by_chance);
        // 0.1 + 0.9 / sqrt(24) of them. Early, twice the noise does less than twice as much.
        const double part = 0.1 + 0.9 / std::sqrt(24);
        EXPECT_GT(by_chance, 0.8 * part * each);
        EXPECT_LT(by_chance, (mm == late ? 1.2 : 1.5) * part * each);
        // Those that switch at another time don't count.
        small.sdc({"set_input_delay 4 -clock c [get_ports {b0 b1 b2 b3 b4 b5 b6 b7 b8 b9 b10 b11}]"});
        const double fewer = delay(small, mm);
        EXPECT_LT(fewer, by_chance);
        EXPECT_GT(fewer, 0);
        small.sdc({"set_input_delay 4 -clock c [get_ports b*]"});
        EXPECT_EQ(delay(small, mm), 0);
        small.sdc({"set_input_delay 1 -clock c [get_ports b*]"});
        EXPECT_EQ(delay(small, mm), by_chance);
    }
    // More than ten large ones.
    Crowd large(std::vector<double>(14, 1.5), "crowd_of_large_ones");
    const double all = delay(large, late);
    large.sdc({"set_case_analysis 0 [get_ports b13]"});
    EXPECT_LT(delay(large, late), all);
}

// The same of what a path has at its own time, one after another and alone, and in what shows it.
TEST(Crosstalk, SmallNeighboursShown)
{
    std::vector<double> farads(24, 0.25);
    farads[0] = 3;
    Crowd f(farads);
    f.sdc({"set_output_delay 1 -clock c [get_ports ya]", "set_input_delay 1.02 -clock c [get_ports {b1 b2 b3 b4}]"});
    const auto delays = f.delays();
    const EdgeId e = Rows::edge(*delays, "u2/A");
    const double part = [&]
    {
        const le::ext::ReadView view = f.session.read();
        const auto details = *f.engine->crosstalk_details(view, f.scenario);
        const PathCrosstalk one = *f.engine->path_crosstalk(view, f.scenario);
        const auto d = details(e, late, rise);
        EXPECT_TRUE(d);
        EXPECT_EQ(d->aggressors.size(), 2u);
        EXPECT_TRUE(d->aggressors[0].small.empty());
        EXPECT_EQ(d->aggressors[1].small.size(), 23u);
        EXPECT_NEAR(d->aggressors[1].from.farads, 23 * 0.00025 * pf, 1e-24);
        EXPECT_EQ(d->delta.delay, delays->crosstalk(e)->delay[late][rise]);
        std::set<double> different;
        for (const double start : {0.9, 1.0, 1.02, 1.05, 1.1, 1.3, 1.02})
        {
            const PathSwitching own{.clock = 0, .clock_edge = 0, .first = start * ns, .last = start * ns, .slew = 0.05 * ns};
            const auto alone = details(e, late, rise, &own);
            const auto found = one(e, late, rise, own);
            EXPECT_EQ(found->delay, alone->delta.delay);
            EXPECT_EQ(found->slew, alone->delta.slew);
            different.insert(found->delay);
        }
        EXPECT_GE(different.size(), 4u);
        const auto text = report::delay_calculation(*delays, f.netlist->find_pin("u1/Z"), f.netlist->find_pin("u2/A"), {.min_max = late, .digits = 9, .crosstalk = details});
        EXPECT_TRUE(text->contains(std::format("23 small neighbours, by chance {:.0f}% of their coupling, fall: coupling 0.005750000 pF, noise up to {:.1f}% of the swing", d->delta.parts[1] * 100,
                                               d->pulses[1].peak * d->delta.parts[1] * 100)))
            << *text;
        const auto nets = report::crosstalk_nets(*f.engine, view, std::vector<std::string>{}, "now");
        const auto row = lines(*nets, "u2/A").at(0);
        EXPECT_EQ(row.back(), "g0");
        EXPECT_EQ(row[4], "24") << *nets;
        return d->delta.parts[1];
    }();
    EXPECT_GT(part, 0.2);
    EXPECT_LT(part, 0.5);
}

// What a report shows behind a delta is what timing used.
TEST(Crosstalk, Detail)
{
    Rows f;
    const auto quiet = f.data();
    const le::ext::ReadView view = f.session.read();
    const auto rc = *f.engine->parasitics(view);
    const Exclusions exclusions;
    const CrosstalkCalculator calculator(view.root(), quiet, *rc, exclusions, {});
    const EdgeId e = Rows::edge(*quiet->clocks().delays_ptr(), "u2/A");
    const auto deltas = calculator.net(f.netlist->find_net("v"));
    ASSERT_TRUE(deltas);
    ASSERT_EQ(deltas->size(), 1u);
    for (int mm : {early, late})
        for (int rf : {rise, fall})
        {
            const auto d = calculator.detail(e, mm, rf);
            ASSERT_TRUE(d);
            ASSERT_EQ(d->aggressors.size(), 1u);
            EXPECT_EQ(d->aggressors[0].from.net, f.netlist->find_net("g"));
            EXPECT_NEAR(d->aggressors[0].from.farads, 0.006 * pf, 1e-24);
            EXPECT_EQ(d->aggressors[0].swing, 1);
            EXPECT_GT(d->driver_ohms, 100);
            EXPECT_GT(d->pulses.at(0).peak, 0.01);
            EXPECT_EQ(d->delta.delay, deltas->front().delay[mm][rf]);
            EXPECT_EQ(d->delta.slew, deltas->front().slew[mm][rf]);
        }
}

// With RC corners of its own a neighbour's early transition can be the slower
// one: the faster of the two counts.
TEST(Crosstalk, NeighbourFasterInTheLateCorner)
{
    Rows f;
    {
        le::ext::WriteView view = f.session.write("corner");
        ASSERT_TRUE(view.create_rc_corner({.name = "heavy", .capacitance_scale = 5.0}));
        const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
        ASSERT_TRUE(view.update_sta_corner(corner, {.rc_corner_early = "heavy", .rc_corner_late = "typ"}));
    }
    f.corner = f.session.read().root().get_rc_corner_by_name("heavy");
    f.wire("v", "u1/Z", "u2/A", f.wire("g", "w1/Z", "w2/A", {}, 0), 6);
    f.option("crosstalk", "1");
    f.option("crosstalk_passes", "1");
    const auto quiet = [&]
    {
        f.option("crosstalk", "0");
        const auto d = f.delays();
        f.option("crosstalk", "1");
        return d;
    }();
    const VertexId neighbour = quiet->graph().vertex(f.netlist->find_pin("w1/Z"), true);
    const EdgeId e = Rows::edge(*quiet, "u2/A");
    const le::ext::ReadView view = f.session.read();
    const auto details = f.engine->crosstalk_details(view, f.scenario);
    ASSERT_TRUE(details && *details);
    for (int mm : {early, late})
        for (int rf : {rise, fall})
        {
            ASSERT_GT(quiet->slew(neighbour, early, rf), quiet->slew(neighbour, late, rf));
            const auto d = (*details)(e, mm, rf);
            ASSERT_TRUE(d);
            ASSERT_EQ(d->aggressors.size(), 1u);
            // Late the neighbour goes the other way, early the same.
            EXPECT_EQ(d->aggressors[0].ramp, quiet->slew(neighbour, late, mm == late ? 1 - rf : rf));
        }
}

// sta_paths: the part of the wire's delay that is crosstalk, as `Total` has it already.
TEST(Crosstalk, PathColumn)
{
    Rows f;
    f.sdc({"set_output_delay 1 -clock c [get_ports ya]"});
    const auto report = [&](std::vector<std::string> args)
    {
        args.insert(args.end(), {"-to", "ya", "-digits", "9", "-columns", "crosstalk"});
        const le::ext::ReadView view = f.session.read();
        const auto text = report::report_paths(*f.engine, view, args, "now");
        EXPECT_TRUE(text) << (text ? "" : text.error().text);
        return text.value_or("");
    };
    // Cell, Wire, Crosstalk, Fanout, Total, ... of the second inverter's row.
    const auto row = [&](const std::string &text) { return lines(text, "u2/A -> Z").at(0); };
    EXPECT_EQ(std::stod(row(report({}))[2]), 0);
    f.option("crosstalk", "1");
    f.sdc({"set_timing_derate -late -dynamic 2"});
    for (const int mm : {early, late})
    {
        const auto cells = row(report({"-check", mm == late ? "setup" : "hold"}));
        const auto d = f.delays();
        const EdgeId e = Rows::edge(*d, "u2/A");
        // An inverter's input: the other transition than the output shown.
        const int rf = cells[5] == "rise" ? fall : rise;
        const double noise = d->crosstalk(e)->delay[mm][rf] * (mm == late ? 2 : 1);
        EXPECT_NEAR(std::stod(cells[2]) * ns, noise, 1e-18);
        EXPECT_NEAR(std::stod(cells[1]) * ns, d->edge(e).delay[mm][rf][rf] + (mm == late ? noise / 2 : 0), 1e-18);
        // A row for the net alone has it too, and its cell's none.
        const std::string split = report({"-split_nets", "-check", mm == late ? "setup" : "hold"});
        const auto net = lines(split, ", RC").at(0);
        EXPECT_NEAR(std::stod(net[1]) * ns, noise, 1e-18);
        EXPECT_NEAR(std::stod(row(split)[0]) * ns, d->edge(d->graph().in_edges(d->graph().vertex(f.netlist->find_pin("u2/Z"), true)).front()).delay[mm][rf][1 - rf], 1e-18);
    }
}

TEST(Crosstalk, WorstNets)
{
    Rows f;
    const auto report = [&](const std::vector<std::string> &args) -> Result<std::string>
    {
        const le::ext::ReadView view = f.session.read();
        return report::crosstalk_nets(*f.engine, view, args, "now");
    };
    ASSERT_FALSE(report({}));
    EXPECT_EQ(report({}).error().id, "STA-RPT-006");
    f.option("crosstalk", "1");
    // A slower net is disturbed more.
    f.sdc({"set_input_transition 0.4 [get_ports b]"});
    f.sdc({"set_output_delay 1 -clock c [get_ports ya]"});
    const auto text = report({"-check", "both", "-digits", "9"});
    ASSERT_TRUE(text) << text.error().text;
    EXPECT_NE(text->find("Setup: crosstalk makes 2 nets slower\n"), std::string::npos) << *text;
    EXPECT_NE(text->find("Hold: crosstalk makes 2 nets faster\n"), std::string::npos) << *text;
    const auto to_v = lines(*text, "u2/A"), to_g = lines(*text, "w2/A");
    ASSERT_EQ(to_v.size(), 2u);
    ASSERT_EQ(to_g.size(), 2u);
    const auto d = f.delays();
    const CrosstalkDelta delta = f.delta("u2/A");
    for (const int mm : {late, early})
    {
        const auto &row = to_v[mm == late ? 0 : 1];
        const int rf = row[3] == "rise" ? rise : fall;
        EXPECT_GE(std::abs(delta.delay[mm][rf]), std::abs(delta.delay[mm][1 - rf]));
        EXPECT_NEAR(std::stod(row[0]) * ns, delta.delay[mm][rf], 1e-18);
        EXPECT_NEAR(std::stod(row[1]) * ns, d->transition_measure().to_table(delta.slew[mm][rf], rf), 1e-18);
        EXPECT_NE(row[2], "-");
        EXPECT_EQ((std::vector(row.begin() + 4, row.end())), (std::vector<std::string>{"1", "v", "u2/A", "g"}));
        // Nothing constrains the other row.
        EXPECT_EQ(to_g[mm == late ? 0 : 1][2], "-");
    }
    // The largest change first, and as many as asked for.
    EXPECT_NE(to_v[0][0], to_g[0][0]);
    EXPECT_EQ(text->find("u2/A") < text->find("w2/A"), std::stod(to_v[0][0]) > std::stod(to_g[0][0]));
    const auto one = report({"-count", "1"});
    ASSERT_TRUE(one);
    EXPECT_NE(one->find("1 more; -count shows more of them"), std::string::npos) << *one;
    EXPECT_EQ(one->find("Hold"), std::string::npos);
    for (const std::vector<std::string> &wrong : std::vector<std::vector<std::string>>{{"-count", "0"}, {"-digits", "16"}, {"-check", "min"}, {"-scenarios", ""}})
    {
        const auto refused = report(wrong);
        ASSERT_FALSE(refused) << wrong[0];
        EXPECT_EQ(refused.error().id, "STA-RPT-001");
    }
    // Neighbours nobody knows, and none at all.
    Rows unknown(false);
    unknown.option("crosstalk", "1");
    {
        const le::ext::ReadView view = unknown.session.read();
        const auto all = report::crosstalk_nets(*unknown.engine, view, std::vector<std::string>{}, "now");
        ASSERT_TRUE(all);
        EXPECT_EQ(lines(*all, "u2/A").at(0).back(), "(unknown)");
    }
    unknown.option("crosstalk_min_share", "1");
    {
        const le::ext::ReadView view = unknown.session.read();
        EXPECT_EQ(lines(*report::crosstalk_nets(*unknown.engine, view, std::vector<std::string>{}, "now"), "u2/A").at(0).back(), "ones)");
    }
    unknown.option("crosstalk_small_chance", "0");
    const le::ext::ReadView view = unknown.session.read();
    const auto quiet = report::crosstalk_nets(*unknown.engine, view, std::vector<std::string>{}, "now");
    ASSERT_TRUE(quiet);
    EXPECT_TRUE(quiet->ends_with("Setup: crosstalk makes 0 nets slower\n")) << *quiet;
}

TEST(Crosstalk, DelayCalculationReport)
{
    Rows f;
    const auto report = [&](int mm)
    {
        const le::ext::ReadView view = f.session.read();
        const auto d = *f.engine->delay_calc(view, f.scenario);
        const auto text = report::delay_calculation(*d, f.netlist->find_pin("u1/Z"), f.netlist->find_pin("u2/A"),
                                                    {.min_max = mm, .digits = 9, .crosstalk = *f.engine->crosstalk_details(view, f.scenario)});
        EXPECT_TRUE(text) << (text ? "" : text.error().text);
        return text.value_or("");
    };
    EXPECT_EQ(report(late).find("rosstalk"), std::string::npos);
    f.option("crosstalk", "1");
    for (const int mm : {early, late})
    {
        const std::string text = report(mm);
        // Rise, then fall. The deltas are the ones in the delays.
        const auto quiet = lines(text, "Delay without crosstalk"), added = lines(text, "Added by crosstalk"), all = lines(text, "    Delay: ");
        ASSERT_EQ(quiet.size(), 2u) << text;
        ASSERT_EQ(added.size(), 2u);
        ASSERT_EQ(all.size(), 2u);
        const CrosstalkDelta delta = f.delta("u2/A");
        for (const int rf : {rise, fall})
        {
            const std::size_t i = rf == rise ? 0 : 1;
            EXPECT_NEAR(std::stod(added[i][3]) * ns, delta.delay[mm][rf], 1e-18);
            EXPECT_NEAR(std::stod(quiet[i][3]) + std::stod(added[i][3]), std::stod(all[i][1]), 2e-9);
        }
        // Against the net late, with it early.
        EXPECT_EQ(lines(text, mm == late ? "g fall: coupling 0.006000000 pF" : "g rise: coupling 0.006000000 pF").size(), 1u) << text;
    }
    f.at(1, 3);
    EXPECT_EQ(lines(report(late), "never during this transition").size(), 2u);
    f.sdc({"set_case_analysis 0 [get_ports b]"});
    EXPECT_EQ(lines(report(late), "no neighbour disturbs this transition").size(), 2u);
}
