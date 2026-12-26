// The C++ API for other extensions (STA-100, include/sta/timing.hpp): its values
// against stored paths and the engine's, results that stay as they are, and
// who is told of new ones.

#include "report_fixture.hpp"
#include "rows_fixture.hpp"

#include "results/snapshot.hpp"
#include "sta/sta.hpp"
#include "sta/timing.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using namespace sta::test;
    using sta::Analysis;
    using sta::Pin;
    using sta::Timing;
    using sta::TimingResults;
    using sta::Transition;

    constexpr double ps = 1e-12;

    void constrain(TextReports &f)
    {
        f.sdc({"create_clock -name clk -period 0.25 [get_ports clk]", "set_propagated_clock clk",
               "set_input_delay 0.05 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]", "set_output_delay 0.1 -clock clk [get_ports out]",
               "set_input_transition 0.02 [all_inputs]", "set_load 0.01 [all_outputs]"});
    }

    template <typename Fixture>
    Timing timing(Fixture &f)
    {
        return Timing::of(f.session.handle());
    }
    template <typename Fixture>
    TimingResults updated(Fixture &f)
    {
        auto results = timing(f).update();
        EXPECT_TRUE(results) << (results ? "" : results.error().text);
        return *results;
    }
    Transition transition(le::StaRiseFall rf) { return rf == le::StaRiseFall::RISE ? Transition::rise : Transition::fall; }

    // Every value along the paths sta_run stores, against the results'. Gives how many steps
    // there were through cells and nets.
    template <typename Fixture>
    std::pair<int, int> expect_stored(Fixture &f)
    {
        Timing t = timing(f);
        const TimingResults r = updated(f);
        const auto id = t.run(std::vector<std::string>{"-check", "both", "-count", "50", "-delay_calculation"});
        EXPECT_TRUE(id);
        std::pair<int, int> steps{};
        const le::ext::ReadView view = f.session.read();
        const le::Root &root = view.root();
        for (const le::StaPathId p : root.get_sta_snapshot_paths(*id))
        {
            const le::StaPathData &path = *root.get_sta_path(p);
            const Analysis analysis = path.check == le::StaPathCheck::SETUP ? Analysis::setup : Analysis::hold;
            std::optional<Pin> before;
            for (const le::StaPathStepId s : root.get_sta_path_steps(p))
            {
                const le::StaPathStepData &step = *root.get_sta_path_step(s);
                SCOPED_TRACE(path.end + " " + step.name);
                const auto pin = r.pin(step.name);
                EXPECT_TRUE(pin);
                if (!pin)
                    break;
                EXPECT_EQ(r.name(*pin), step.name);
                // No path is worse than the slack at a pin on it.
                const auto slack = r.slack(*pin, analysis, path.scenario);
                EXPECT_EQ(slack.has_value(), !step.name.ends_with("/CK"));
                if (slack)
                    EXPECT_LE(*slack, path.slack + 1e-18);
                EXPECT_NEAR(r.slew(*pin, analysis, transition(step.rf), path.scenario).value_or(-1), step.slew, 1e-18);
                if (step.capacitance)
                    EXPECT_NEAR(r.load(*pin, analysis, transition(step.rf), path.scenario).value_or(-1), *step.capacitance, 1e-24);
                if (const le::StaDelayCalculationId how = root.get_sta_path_step_delay_calculation(s); how.valid() && before)
                {
                    const le::StaDelayCalculationData &c = *root.get_sta_delay_calculation(how);
                    int found = 0;
                    for (const sta::PinDelay &d : r.delays_to(*pin, analysis, path.scenario))
                        if (d.from == *before && d.from_transition == transition(c.from_rf) && d.transition == transition(step.rf) && std::abs(d.delay - c.delay) < 1e-18)
                        {
                            ++found;
                            EXPECT_NEAR(d.slew, c.slew, 1e-18);
                            EXPECT_NEAR(d.crosstalk, c.crosstalk_delay, 1e-18);
                            EXPECT_EQ(d.net, c.arc.empty());
                        }
                    EXPECT_GE(found, 1);
                    ++(c.arc.empty() ? steps.second : steps.first);
                }
                before = pin;
            }
        }
        for (const le::StaSummaryId s : root.get_sta_snapshot_summaries(*id))
        {
            const le::StaSummaryData &stored = *root.get_sta_summary(s);
            const Analysis analysis = stored.check == le::StaSummaryCheck::SETUP ? Analysis::setup : Analysis::hold;
            const auto groups = r.groups(analysis, stored.scenario);
            const auto g = std::ranges::find(groups, stored.group, &sta::GroupSummary::name);
            EXPECT_NE(g, groups.end());
            if (g == groups.end())
                continue;
            EXPECT_EQ(g->slack.worst, stored.worst_slack);
            EXPECT_EQ(g->slack.total_negative, stored.total_negative_slack);
            EXPECT_EQ(g->slack.failing, static_cast<std::size_t>(stored.failing_endpoints));
            EXPECT_EQ(g->slack.endpoints, static_cast<std::size_t>(stored.endpoints));
            // And by its endpoints.
            std::size_t ends = 0;
            double worst = 1;
            for (const sta::EndpointSlack &e : r.endpoints(analysis, stored.scenario))
                if (e.group == g->group)
                {
                    ++ends;
                    worst = std::min(worst, e.slack);
                }
            EXPECT_EQ(ends, g->slack.endpoints);
            EXPECT_EQ(worst, stored.worst_slack);
        }
        return steps;
    }
}

TEST(TimingApi, AsStoredPaths)
{
    TextReports f("reg2reg");
    constrain(f);
    const auto [cells, nets] = expect_stored(f);
    EXPECT_GT(cells, 5);
    EXPECT_GT(nets, 5);
    Rows rows;
    rows.sdc({"set_output_delay 1 -clock c [all_outputs]"});
    EXPECT_GT(expect_stored(rows).second, 5);
    rows.option("crosstalk", "1");
    EXPECT_GT(expect_stored(rows).second, 5);
}

TEST(TimingApi, Arrivals)
{
    TextReports f("reg2reg");
    constrain(f);
    const TimingResults r = updated(f);
    std::size_t timed = 0;
    for (std::uint32_t i = 0; i < r.pin_count(); ++i)
        for (const Analysis analysis : {Analysis::hold, Analysis::setup})
        {
            // The worst of them has the pin's slack.
            std::optional<double> worst;
            for (const sta::PinArrival &a : r.arrivals({i}, analysis, f.scenario))
            {
                EXPECT_EQ(a.clock, "clk");
                EXPECT_EQ(a.launch, Transition::rise);
                EXPECT_FALSE(a.clock_as_data);
                if (!a.required)
                    continue;
                const double slack = analysis == Analysis::setup ? *a.required - a.arrival : a.arrival - *a.required;
                worst = std::min(worst.value_or(slack), slack);
            }
            const auto slack = r.slack({i}, analysis, f.scenario);
            EXPECT_EQ(worst.has_value(), slack.has_value()) << r.name({i});
            if (worst && slack)
            {
                EXPECT_NEAR(*worst, *slack, 1e-18) << r.name({i});
                ++timed;
            }
        }
    EXPECT_GT(timed, 15u);
    // By hand: the input delay, and nothing at the clock's own pins.
    const auto a = r.arrivals(*r.pin("a"), Analysis::setup, f.scenario);
    ASSERT_EQ(a.size(), 2u);
    EXPECT_NEAR(a[0].arrival, 50 * ps, 1e-18);
    EXPECT_TRUE(r.arrivals(*r.pin("ckb/A"), Analysis::setup, f.scenario).empty());
    EXPECT_FALSE(r.slack(*r.pin("ckb/A"), Analysis::setup));

    // Paths that no clock launches have no name for it, and are checked by a delay alone.
    TextReports g("reg2reg");
    g.sdc({"set_max_delay 1 -from [get_ports a] -to [get_pins r1/D]"});
    const auto free = updated(g).arrivals(*r.pin("a"), Analysis::setup, g.scenario);
    ASSERT_FALSE(free.empty());
    EXPECT_EQ(free.front().clock, "");
    // Less the register's setup time.
    EXPECT_NEAR(free.front().required.value_or(0), 0.95e-9, 0.02e-9);
}

TEST(TimingApi, FindsPins)
{
    TextReports f("reg2reg");
    constrain(f);
    const TimingResults r = updated(f);
    EXPECT_EQ(r.design(), f.netlist->top());
    std::size_t ports = 0;
    for (std::uint32_t i = 0; i < r.pin_count(); ++i)
    {
        const Pin pin{i};
        EXPECT_EQ(r.pin(r.name(pin)), pin);
        const auto id = r.pin_id(pin);
        const le::PortId port = r.port_id(pin);
        EXPECT_NE(id.id.valid(), port.valid());
        if (port.valid())
        {
            ++ports;
            EXPECT_EQ(r.port(port), pin);
        }
        else
            EXPECT_EQ(r.pin(id), pin);
    }
    EXPECT_EQ(ports, 5u);
    // What isn't there.
    const Pin none{static_cast<std::uint32_t>(r.pin_count())};
    EXPECT_FALSE(r.pin("u9/A"));
    EXPECT_FALSE(r.pin(le::OccurrenceOf<le::PinId>{}));
    EXPECT_FALSE(r.port(le::PortId{}));
    EXPECT_EQ(r.name(none), "");
    EXPECT_FALSE(r.pin_id(none).id.valid());
    EXPECT_FALSE(r.port_id(none).valid());
    EXPECT_FALSE(r.slack(none, Analysis::setup));
    EXPECT_FALSE(r.slew(none, Analysis::setup, Transition::rise, f.scenario));
    EXPECT_FALSE(r.load(none, Analysis::setup, Transition::rise, f.scenario));
    EXPECT_TRUE(r.arrivals(none, Analysis::setup, f.scenario).empty());
    EXPECT_TRUE(r.delays_to(none, Analysis::setup, f.scenario).empty());
    // Nor another scenario.
    const le::StaScenarioId other;
    const Pin d = *r.pin("r3/D");
    EXPECT_FALSE(r.slack(d, Analysis::setup, other));
    EXPECT_FALSE(r.slew(d, Analysis::setup, Transition::rise, other));
    EXPECT_FALSE(r.load(d, Analysis::setup, Transition::rise, other));
    EXPECT_TRUE(r.arrivals(d, Analysis::setup, other).empty());
    EXPECT_TRUE(r.delays_to(d, Analysis::setup, other).empty());
    EXPECT_TRUE(r.endpoints(Analysis::setup, other).empty());
    EXPECT_TRUE(r.groups(Analysis::setup, other).empty());
    EXPECT_FALSE(r.summary(Analysis::setup, other).worst);
    // An input drives no net.
    EXPECT_FALSE(r.load(d, Analysis::setup, Transition::rise, f.scenario));
}

// The worst over scenarios, and each one's own.
TEST(TimingApi, OfEachScenario)
{
    TextReports f("reg2reg");
    constrain(f);
    const le::StaScenarioId first = f.scenario;
    f.second("slow");
    f.sdc({"create_clock -name clk -period 0.1 [get_ports clk]", "set_input_delay 0.05 -clock clk [get_ports a]"});
    const TimingResults r = updated(f);
    ASSERT_EQ(r.scenarios().size(), 2u);
    const le::StaScenarioId second = r.scenarios()[0] == first ? r.scenarios()[1] : r.scenarios()[0];
    const Pin d = *r.pin("r1/D");
    const auto a = r.slack(d, Analysis::setup, first), b = r.slack(d, Analysis::setup, second);
    ASSERT_TRUE(a && b);
    EXPECT_NE(*a, *b);
    EXPECT_EQ(r.slack(d, Analysis::setup), std::min(*a, *b));
}

// Results stay as they were, whatever changes; and say whether they are up to date.
TEST(TimingApi, ResultsNeverChange)
{
    struct Change
    {
        const char *what;
        std::function<void(TextReports &)> make;
        bool same_pins = true;
    };
    const Change changes[] = {
        {"a constraint", [](TextReports &f) { f.sdc({"set_input_delay 0.07 -clock clk [get_ports a]"}); }},
        {"a derate another extension makes",
         [](TextReports &f)
         {
             le::ext::WriteView view = f.session.write("slow down");
             ASSERT_TRUE(view.create_sta_derate({.mode = f.mode, .value = 1.05, .early_late = le::StaEarlyLate::LATE}));
         }},
        {"an option", [](TextReports &f) { f.option("transition_lower_pct", "20"); }},
        {"undo", [](TextReports &f) { f.undo(); }},
        {"the netlist",
         [](TextReports &f)
         {
             le::ext::WriteView view = f.session.write("swap");
             const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)).id; };
             const auto net = view.root().get_pin(pin("g2/A1"))->net;
             ASSERT_TRUE(view.update_pin(pin("g1/A"), {.net = net}));
         },
         false},
        {"a new engine", [](TextReports &f) { sta::reset(f.ctx); f.engine = sta::engine(f.ctx); }, false},
    };
    for (const Change &c : changes)
    {
        SCOPED_TRACE(c.what);
        TextReports f("reg2reg");
        constrain(f);
        const TimingResults old = updated(f);
        const auto up_to_date = [&](const TimingResults &r)
        {
            const le::ext::ReadView view = f.session.read();
            return timing(f).up_to_date(r, view);
        };
        const auto all = [&](const TimingResults &r)
        {
            std::vector<std::optional<double>> out;
            for (std::uint32_t i = 0; i < r.pin_count(); ++i)
                for (const Analysis analysis : {Analysis::hold, Analysis::setup})
                {
                    out.push_back(r.slack({i}, analysis));
                    out.push_back(r.slew({i}, analysis, Transition::rise, f.scenario));
                    for (const sta::PinDelay &d : r.delays_to({i}, analysis, f.scenario))
                        out.push_back(d.delay);
                }
            return out;
        };
        const auto before = all(old);
        EXPECT_TRUE(up_to_date(old));
        EXPECT_TRUE(up_to_date(updated(f)));
        EXPECT_TRUE(up_to_date(old));
        c.make(f);
        EXPECT_FALSE(up_to_date(old));
        const TimingResults now = updated(f);
        EXPECT_TRUE(up_to_date(now));
        EXPECT_FALSE(up_to_date(old));
        EXPECT_EQ(all(old), before);
        EXPECT_EQ(now.same_pins(old), c.same_pins);
        if (std::string(c.what) != "a new engine")
            EXPECT_NE(all(now), before);
    }
}

// Results take no lock, and an update can use a view that is open.
TEST(TimingApi, InsideAView)
{
    TextReports f("reg2reg");
    constrain(f);
    Timing t = timing(f);
    const TimingResults r = updated(f);
    const Pin d = *r.pin("r3/D");
    const auto slack = r.slack(d, Analysis::setup);
    {
        const le::ext::WriteView view = f.ctx.write("edit");
        EXPECT_EQ(r.slack(d, Analysis::setup), slack);
        EXPECT_FALSE(r.arrivals(d, Analysis::setup, f.scenario).empty());
    }
    const le::ext::ReadView view = f.ctx.read();
    const auto again = t.update(view);
    ASSERT_TRUE(again);
    EXPECT_EQ(again->slack(d, Analysis::setup), slack);
    EXPECT_TRUE(t.up_to_date(*again, view));
}

// What would wait for itself is caught where Layout Engine checks its lock.
TEST(TimingApiDeathTest, UpdateInsideAView)
{
#ifdef NDEBUG
    GTEST_SKIP() << "only debug builds check the lock";
#else
    TextReports f("reg2reg");
    constrain(f);
    Timing t = timing(f);
    EXPECT_DEATH(
        {
            const le::ext::ReadView view = f.ctx.read();
            (void)t.update();
        },
        "");
#endif
}

TEST(TimingApi, MakesTheDefaultScenario)
{
    SdcFixture f("reg2reg");
    Timing t = timing(f);
    {
        const le::ext::ReadView view = f.session.read();
        const auto refused = t.update(view);
        ASSERT_FALSE(refused);
        EXPECT_EQ(refused.error().id, "STA-SCN-009");
    }
    const auto made = t.update();
    ASSERT_TRUE(made);
    EXPECT_EQ(made->scenarios().size(), 1u);
}

TEST(TimingApi, Refused)
{
    TextReports f("reg2reg");
    constrain(f);
    Timing t = timing(f);
    const auto run = t.run(std::vector<std::string>{"-count", "none"});
    ASSERT_FALSE(run);
    EXPECT_NE(run.error().id, "");
    ASSERT_TRUE(f.session.write("off").update_sta_scenario(f.scenario, {.active = false}));
    const auto update = t.update();
    ASSERT_FALSE(update);
    EXPECT_EQ(update.error().id, "STA-SCN-009");
    // Any extension's context will do.
    EXPECT_TRUE(Timing::of(le::ext::ExtensionContext(f.session.handle(), "liberty")));
}

TEST(TimingApi, CallsListeners)
{
    TextReports f("reg2reg");
    constrain(f);
    Timing t = timing(f);
    std::vector<std::optional<double>> first, second;
    const auto slack = [](const TimingResults &r) { return r.slack(*r.pin("r1/D"), Analysis::setup); };
    const auto one = t.on_update([&](const TimingResults &r) { first.push_back(slack(r)); });
    const auto r = updated(f);
    ASSERT_EQ(first.size(), 1u);
    EXPECT_EQ(first.back(), slack(r));
    // Nothing new.
    updated(f);
    ASSERT_TRUE(t.run());
    EXPECT_EQ(first.size(), 1u);
    // One added later gets what there is, the other nothing again.
    const auto two = t.on_update([&](const TimingResults &r) { second.push_back(slack(r)); });
    ASSERT_TRUE(t.run());
    EXPECT_EQ(first.size(), 1u);
    EXPECT_EQ(second.size(), 1u);
    // sta_run after an edit tells both, also when it stores nothing.
    f.option("result_retention", "0");
    f.sdc({"set_input_delay 0.08 -clock clk [get_ports a]"});
    EXPECT_EQ(first.size(), 1u);
    ASSERT_TRUE(sta::results::run(f.ctx, *f.engine, std::vector<std::string>{"-no_paths"}));
    ASSERT_EQ(first.size(), 2u);
    EXPECT_EQ(second.size(), 2u);
    EXPECT_NEAR(*first[0] - *first[1], 30 * ps, 1e-15);
    // An update with somebody's view tells nobody; the next one does.
    f.sdc({"set_input_delay 0.09 -clock clk [get_ports a]"});
    {
        const le::ext::ReadView view = f.session.read();
        ASSERT_TRUE(t.update(view));
    }
    EXPECT_EQ(first.size(), 2u);
    updated(f);
    EXPECT_EQ(first.size(), 3u);
    t.remove_listener(one);
    t.remove_listener(12345);
    f.sdc({"set_input_delay 0.1 -clock clk [get_ports a]"});
    updated(f);
    EXPECT_EQ(first.size(), 3u);
    EXPECT_EQ(second.size(), 4u);
    // They stay when the engine goes.
    sta::reset(f.ctx);
    f.engine = sta::engine(f.ctx);
    updated(f);
    EXPECT_EQ(second.size(), 5u);
    t.remove_listener(two);
}

// A scenario that wasn't timed then is new to a listener.
TEST(TimingApi, CallsListenersForEachScenario)
{
    TextReports f("reg2reg");
    constrain(f);
    f.second("other");
    f.sdc({"create_clock -name clk -period 0.1 [get_ports clk]"});
    Timing t = timing(f);
    std::vector<std::size_t> scenarios;
    t.on_update([&](const TimingResults &r) { scenarios.push_back(r.scenarios().size()); });
    ASSERT_TRUE(t.run(std::vector<std::string>{"-scenarios", "default"}));
    ASSERT_TRUE(t.run(std::vector<std::string>{"-scenarios", "default"}));
    EXPECT_EQ(scenarios, (std::vector<std::size_t>{1}));
    updated(f);
    EXPECT_EQ(scenarios, (std::vector<std::size_t>{1, 2}));
    ASSERT_TRUE(t.run(std::vector<std::string>{"-scenarios", "default"}));
    EXPECT_EQ(scenarios.size(), 2u);
}

// A listener may edit and update, and isn't called for that itself; and it may
// remove another before that is called.
TEST(TimingApi, ListenersMayEdit)
{
    TextReports f("reg2reg");
    constrain(f);
    Timing t = timing(f);
    int calls = 0, others = 0;
    std::optional<double> after;
    Timing::ListenerId other = 0;
    t.on_update(
        [&](const TimingResults &)
        {
            ++calls;
            t.remove_listener(other);
            {
                le::ext::WriteView view = f.ctx.write("fix");
                ASSERT_TRUE(sta::model::set_option(view, "shared_clock_credit", calls % 2 ? "0" : "1"));
            }
            const auto again = t.update();
            ASSERT_TRUE(again);
            after = again->slack(*again->pin("r3/D"), Analysis::setup);
        });
    other = t.on_update([&](const TimingResults &) { ++others; });
    updated(f);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(others, 0);
    EXPECT_TRUE(after);
    // Its own edit is new to it at the next update.
    updated(f);
    EXPECT_EQ(calls, 2);
}

TEST(TimingApi, ReadFromSeveralThreads)
{
    TextReports f("reg2reg");
    constrain(f);
    const TimingResults r = updated(f);
    const auto sum = [&]
    {
        double out = 0;
        for (std::uint32_t i = 0; i < r.pin_count(); ++i)
        {
            const Pin pin = *r.pin(r.name({i}));
            out += r.slack(pin, Analysis::setup).value_or(0) + static_cast<double>(r.delays_to(pin, Analysis::hold, f.scenario).size());
        }
        return out;
    };
    std::vector<double> sums(4);
    {
        std::vector<std::jthread> threads;
        for (double &s : sums)
            threads.emplace_back([&] { s = sum(); });
        // Meanwhile timing goes on.
        f.sdc({"set_input_delay 0.08 -clock clk [get_ports a]"});
        updated(f);
    }
    for (const double s : sums)
        EXPECT_EQ(s, sums.front());
}
