// Timing as computed properties (STA-073): against the C++ API, the stored paths and
// the reports; which scenario they are of; and what the timing kept between
// reads depends on.

#include "report_fixture.hpp"
#include "rows_fixture.hpp"

#include "report/clocks.hpp"
#include "results/snapshot.hpp"
#include "sta/sta.hpp"
#include "sta/timing.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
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

    constexpr double fF = 1e-3; // in pF, the user unit

    void constrain(TextReports &f)
    {
        f.sdc({"create_clock -name clk -period 0.25 [get_ports clk]", "set_propagated_clock clk",
               "set_input_delay 0.05 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]", "set_output_delay 0.1 -clock clk [get_ports out]",
               "set_input_transition 0.02 [all_inputs]", "set_load 0.01 [all_outputs]"});
    }

    // Reads properties by the timed netlist's names.
    template <typename Fixture>
    struct Reader
    {
        Fixture &f;

        std::optional<le::PropertyValue> value(const le::ObjectId &id, const std::string &name, const le::Occurrence &where = {}) const
        {
            const le::ext::ReadView view = f.session.read();
            const auto out = view.property(id, "." + name, where);
            EXPECT_TRUE(out) << name << ": " << (out ? "" : out.error());
            return out ? *out : std::nullopt;
        }
        std::optional<le::PropertyValue> pin(const std::string &pin, const std::string &name) const
        {
            const Index p = f.netlist->find_pin(pin);
            EXPECT_NE(p, sta::netlist::none) << pin;
            if (f.netlist->pins()[p].is_port())
                return value(f.netlist->pins()[p].port, name);
            const auto at = f.netlist->pin_occurrence(p);
            return value(at.id, name, at.occurrence);
        }
        std::optional<le::PropertyValue> net(const std::string &net, const std::string &name) const
        {
            const auto at = f.netlist->net_occurrence(f.netlist->find_net(net));
            return value(at.id, name, at.occurrence);
        }
        std::optional<le::PropertyValue> instance(const std::string &instance, const std::string &name) const
        {
            const auto at = f.netlist->occurrence(f.netlist->find_instance(instance));
            return value(at.id, name, at.occurrence);
        }

        static std::optional<double> number(const std::optional<le::PropertyValue> &v)
        {
            if (!v)
                return std::nullopt;
            return v->type == le::PropertyValue::Type::DOUBLE ? v->double_value : static_cast<double>(v->int_value);
        }
        static std::string text(const std::optional<le::PropertyValue> &v) { return v ? v->string_value : "none"; }
    };
    template <typename Fixture>
    Reader(Fixture &) -> Reader<Fixture>;

    // A property in user units (`scale`) against a value in SI units.
    void expect_same(const std::optional<double> &read, const std::optional<double> &si, double scale, const std::string &what)
    {
        EXPECT_EQ(read.has_value(), si.has_value()) << what;
        if (read && si)
            EXPECT_NEAR(*read, *si / scale, 1e-12) << what;
    }

    template <typename Fixture>
    TimingResults updated(Fixture &f)
    {
        auto results = Timing::of(f.session.handle()).update();
        EXPECT_TRUE(results) << (results ? "" : results.error().text);
        return *results;
    }

    // Every pin's values against the C++ API's, and those of the pins of stored paths against
    // the paths'. Gives how many paths and steps there were.
    template <typename Fixture>
    std::pair<int, int> expect_api_and_paths(Fixture &f)
    {
        const TimingResults r = updated(f);
        const Reader read{f};
        std::map<std::string, std::map<Analysis, double>> ends;
        for (const Analysis a : {Analysis::setup, Analysis::hold})
            for (const sta::EndpointSlack &e : r.endpoints(a, f.scenario))
            {
                const auto [at, added] = ends[r.name(e.pin)].try_emplace(a, e.slack);
                at->second = std::min(at->second, e.slack);
            }
        for (std::uint32_t i = 0; i < r.pin_count(); ++i)
        {
            const Pin pin{i};
            const std::string name = r.name(pin);
            for (const Analysis a : {Analysis::setup, Analysis::hold})
            {
                const std::string kind = a == Analysis::setup ? "sta_setup_" : "sta_hold_", what = name + " " + kind;
                const auto get = [&](const std::string &p) { return read.number(read.pin(name, kind + p)); };
                auto slack = r.slack(pin, a);
                if (const auto end = ends.find(name); end != ends.end() && end->second.contains(a))
                    slack = end->second.at(a);
                expect_same(get("slack"), slack, ns, what + "slack");
                const auto arrival = get("arrival"), required = get("required");
                EXPECT_EQ(arrival.has_value(), !r.arrivals(pin, a, f.scenario).empty()) << what;
                EXPECT_EQ(required.has_value(), slack.has_value()) << what;
                if (slack)
                    EXPECT_NEAR(*slack / ns, a == Analysis::setup ? *required - *arrival : *arrival - *required, 1e-12) << what;
                expect_same(get("slew_rise"), r.slew(pin, a, Transition::rise, f.scenario), ns, what + "slew_rise");
                expect_same(get("slew_fall"), r.slew(pin, a, Transition::fall, f.scenario), ns, what + "slew_fall");
                std::optional<double> crosstalk;
                for (const sta::PinDelay &d : r.delays_to(pin, a, f.scenario))
                    if (d.net)
                        crosstalk = !crosstalk ? d.crosstalk : a == Analysis::setup ? std::max(*crosstalk, d.crosstalk) : std::min(*crosstalk, d.crosstalk);
                if (crosstalk)
                    expect_same(get("crosstalk"), crosstalk, ns, what + "crosstalk");
            }
            const auto rise = r.load(pin, Analysis::setup, Transition::rise, f.scenario), fall = r.load(pin, Analysis::setup, Transition::fall, f.scenario);
            expect_same(read.number(read.pin(name, "sta_load")), rise ? std::optional(std::max(*rise, *fall)) : std::nullopt, pf, name + " load");
            EXPECT_EQ(read.number(read.pin(name, "sta_ends_paths")), ends.contains(name) ? 1 : 0) << name;
        }

        const auto id = Timing::of(f.session.handle()).run(std::vector<std::string>{"-check", "both", "-count", "500", "-per_endpoint", "100"});
        EXPECT_TRUE(id);
        std::pair<int, int> out{};
        std::set<std::string> starts;
        std::map<std::pair<std::string, le::StaPathCheck>, double> worst;
        struct Step
        {
            std::string name;
            le::StaPathCheck check;
            double slack, slew;
            std::optional<double> load;
            bool rise;
        };
        std::vector<Step> steps;
        {
            const le::ext::ReadView view = f.session.read();
            const le::Root &root = view.root();
            for (const le::StaPathId p : root.get_sta_snapshot_paths(*id))
            {
                const le::StaPathData &path = *root.get_sta_path(p);
                ++out.first;
                starts.insert(path.start);
                const auto [at, added] = worst.try_emplace({path.end, path.check}, path.slack);
                at->second = std::min(at->second, path.slack);
                for (const le::StaPathStepId s : root.get_sta_path_steps(p))
                {
                    const le::StaPathStepData &step = *root.get_sta_path_step(s);
                    steps.push_back({step.name, path.check, path.slack, step.slew, step.capacitance, step.rf == le::StaRiseFall::RISE});
                }
            }
        }
        for (const auto &[end, slack] : worst)
            expect_same(read.number(read.pin(end.first, end.second == le::StaPathCheck::SETUP ? "sta_setup_slack" : "sta_hold_slack")), slack, ns, end.first);
        for (std::uint32_t i = 0; i < r.pin_count(); ++i)
        {
            const std::string name = r.name({i});
            EXPECT_EQ(read.number(read.pin(name, "sta_starts_paths")), starts.contains(name) ? 1 : 0) << name;
        }
        for (const Step &s : steps)
        {
            ++out.second;
            const std::string kind = s.check == le::StaPathCheck::SETUP ? "sta_setup_" : "sta_hold_";
            // Not on a clock's network, where paths start.
            if (const auto slack = read.number(read.pin(s.name, kind + "slack")))
                EXPECT_LE(*slack, s.slack / ns + 1e-9) << s.name;
            else
                EXPECT_TRUE(starts.contains(s.name)) << s.name;
            expect_same(read.number(read.pin(s.name, kind + (s.rise ? "slew_rise" : "slew_fall"))), s.slew, ns, s.name);
            if (s.load)
                EXPECT_GE(read.number(read.pin(s.name, "sta_load")).value_or(-1), *s.load / pf - 1e-12) << s.name;
        }
        return out;
    }
}

TEST(TimingProperties, AsTheApiAndStoredPaths)
{
    TextReports f("reg2reg");
    constrain(f);
    const auto [paths, steps] = expect_api_and_paths(f);
    EXPECT_GT(paths, 8);
    EXPECT_GT(steps, 20);
    Rows rows;
    rows.sdc({"set_input_delay 0.1 -clock c [get_ports {a b}]", "set_output_delay 1 -clock c [all_outputs]"});
    expect_api_and_paths(rows);
    rows.option("crosstalk", "1");
    ASSERT_TRUE(rows.session.write("crosstalk").update_sta_scenario(rows.scenario, {.crosstalk = true}));
    expect_api_and_paths(rows);
    const Reader read{rows};
    EXPECT_GT(read.number(read.pin("u2/A", "sta_setup_crosstalk")).value_or(0), 0);
    EXPECT_LT(read.number(read.pin("u2/A", "sta_hold_crosstalk")).value_or(0), 0);
    EXPECT_EQ(read.number(read.pin("u1/A", "sta_setup_crosstalk")), 0);
    // A cell's output is behind no net.
    EXPECT_FALSE(read.pin("u1/Z", "sta_setup_crosstalk"));
}

// The arrival and required time at an endpoint are its worst path's, without what both clocks share.
TEST(TimingProperties, ArrivalOfTheWorstPath)
{
    TextReports f("reg2reg");
    constrain(f);
    f.sdc({"set_timing_derate -early 0.8", "set_timing_derate -late 1.2"});
    const Reader read{f};
    const auto id = Timing::of(f.session.handle()).run(std::vector<std::string>{"-check", "both", "-count", "1"});
    ASSERT_TRUE(id);
    std::vector<le::StaPathData> paths;
    {
        const le::ext::ReadView view = f.session.read();
        for (const le::StaPathId p : view.root().get_sta_snapshot_paths(*id))
            paths.push_back(*view.root().get_sta_path(p));
    }
    ASSERT_GE(paths.size(), 2u);
    EXPECT_TRUE(std::ranges::any_of(paths, [](const le::StaPathData &p) { return p.shared_clock_credit > 0 && p.slack < 0; }));
    for (const le::StaPathData &p : paths)
    {
        const std::string kind = p.check == le::StaPathCheck::SETUP ? "sta_setup_" : "sta_hold_";
        expect_same(read.number(read.pin(p.end, kind + "arrival")), p.arrival, ns, p.end + kind);
        expect_same(read.number(read.pin(p.end, kind + "required")), p.required, ns, p.end + kind);
        expect_same(read.number(read.pin(p.end, kind + "slack")), p.slack, ns, p.end + kind);
    }
}

// A filter on slack gives the pins of every failing path, and no others.
TEST(TimingProperties, FilterGivesTheFailingCone)
{
    TextReports f("reg2reg");
    constrain(f);
    f.option("shared_clock_credit", "0"); // else a pin's slack has the pessimism that endpoints' are without
    f.crpr = false;
    f.slacks();
    std::set<std::string> failing, all;
    for (const Whole &w : f.all())
        if (w.check.mm == late)
            for (std::size_t i = w.launched ? 1 : 0; i < w.points.size(); ++i)
            {
                const std::string name = f.netlist->pin_name(f.timed->arrivals().graph().vertices()[w.points[i].v].pin);
                all.insert(name);
                if (w.slack() < 0)
                    failing.insert(name);
            }
    ASSERT_FALSE(failing.empty());
    ASSERT_LT(failing.size(), all.size());
    std::set<std::string> found;
    {
        const le::ext::ReadView view = f.session.read();
        for (Index i = 0; i < f.netlist->instances().size(); ++i)
        {
            const auto pins = view.get_pins({.of_instance = f.netlist->instances()[i].instance, .filter = ".sta_setup_slack < 0"});
            ASSERT_TRUE(pins) << pins.error();
            for (const le::PinId p : *pins)
                found.insert(f.netlist->pin_name(f.netlist->pin({p, {}})));
        }
    }
    std::erase_if(failing, [&](const std::string &name) { return f.netlist->pins()[f.netlist->find_pin(name)].is_port(); });
    EXPECT_EQ(found, failing);
}

TEST(TimingProperties, PinsAndCells)
{
    TextReports f("reg2reg");
    constrain(f);
    f.sdc({"set_case_analysis 1 [get_ports rst_n]"});
    const Reader read{f};
    EXPECT_EQ(read.text(read.pin("r1/CK", "sta_clocks")), "clk");
    EXPECT_EQ(read.text(read.pin("ckb/A", "sta_clocks")), "clk");
    EXPECT_FALSE(read.pin("r1/D", "sta_clocks"));
    EXPECT_EQ(read.number(read.pin("rst_n", "sta_constant")), 1);
    EXPECT_EQ(read.number(read.pin("r1/RN", "sta_constant")), 1);
    EXPECT_EQ(read.number(read.pin("g2/A2", "sta_constant")), 1); // a tie cell's
    EXPECT_FALSE(read.pin("g2/A1", "sta_constant"));
    EXPECT_NEAR(*read.number(read.pin("r1/CK", "sta_capacitance")), ck_cap / pf, 1e-9);
    EXPECT_NEAR(*read.number(read.pin("out", "sta_capacitance")), 0.01, 1e-12);
    // On a clock's network there is no data.
    for (const char *none : {"sta_setup_slack", "sta_setup_arrival", "sta_setup_required", "sta_hold_slack"})
        EXPECT_FALSE(read.pin("r1/CK", none)) << none;

    // Library cells and pins, as tokens that lead on.
    const std::string cell = read.text(read.instance("g1", "sta_liberty_cell")), pin = read.text(read.pin("g1/B", "sta_liberty_pin"));
    EXPECT_TRUE(cell.starts_with("liberty_cell:") && cell.ends_with("/NAND2_X1")) << cell;
    EXPECT_EQ(pin, "liberty_pin:" + cell.substr(cell.find(':') + 1) + "/B");
    const auto slack = [&](const char *p) { return *read.number(read.pin(p, "sta_setup_slack")); };
    EXPECT_EQ(read.number(read.instance("g1", "sta_setup_slack")), std::min({slack("g1/A"), slack("g1/B"), slack("g1/Z")}));
    EXPECT_FALSE(read.instance("ckb", "sta_setup_slack"));
    EXPECT_FALSE(read.instance("ckb", "sta_hold_slack"));
}

TEST(TimingProperties, Nets)
{
    Rows f;
    const Reader read{f};
    const auto get = [&](const char *net, const char *name) { return read.number(read.net(net, name)).value_or(-1); };
    // 6 fF of wire and 6 to g, and an inverter.
    EXPECT_NEAR(get("v", "sta_wire_capacitance"), 12 * fF, 1e-9);
    EXPECT_NEAR(get("v", "sta_coupling_capacitance"), 6 * fF, 1e-9);
    EXPECT_NEAR(get("v", "sta_pin_capacitance"), inv_cap / pf, 1e-9);
    EXPECT_NEAR(get("v", "sta_capacitance"), 12 * fF + inv_cap / pf, 1e-9);
    EXPECT_EQ(get("v", "sta_fanout"), 1);
    EXPECT_EQ(read.text(read.net("v", "sta_rc_source")), "parasitics:mock");
    EXPECT_EQ(read.text(read.net("ya", "sta_rc_source")), "none");
    EXPECT_EQ(get("ya", "sta_wire_capacitance"), 0);
    EXPECT_EQ(get("ya", "sta_coupling_capacitance"), 0);
    EXPECT_FALSE(read.net("v", "sta_setup_slack")); // nothing checks it
    f.sdc({"set_input_delay 0.1 -clock c [get_ports a]", "set_output_delay 1 -clock c [all_outputs]"});
    EXPECT_TRUE(read.net("v", "sta_setup_slack"));
    EXPECT_EQ(get("v", "sta_setup_slack"), *read.number(read.pin("u1/Z", "sta_setup_slack")));
    EXPECT_EQ(get("a", "sta_hold_slack"), *read.number(read.pin("a", "sta_hold_slack")));
}

// The totals of a scenario are the summaries', and a clock's numbers its report's.
TEST(TimingProperties, ScenariosAndClocks)
{
    TextReports f("reg2reg");
    constrain(f);
    const Reader read{f};
    const TimingResults r = updated(f);
    for (const Analysis a : {Analysis::setup, Analysis::hold})
    {
        const std::string kind = a == Analysis::setup ? "setup_" : "hold_";
        const sta::SlackSummary s = r.summary(a, f.scenario);
        expect_same(read.number(read.value(f.scenario, kind + "worst_slack")), s.worst, ns, kind);
        expect_same(read.number(read.value(f.scenario, kind + "total_negative_slack")), s.total_negative, ns, kind);
        EXPECT_EQ(read.number(read.value(f.scenario, kind + "failing_endpoints")), static_cast<double>(s.failing));
    }
    EXPECT_GT(r.summary(Analysis::setup, f.scenario).failing, 0u);

    le::StaClockId clock;
    {
        const le::ext::ReadView view = f.session.read();
        clock = view.root().get_sta_mode_clocks(f.mode).front();
    }
    const auto row = TextReports::row(f.body(&sta::report::clock_skew, {"-count", "0"}), "clk rise");
    ASSERT_GE(row.size(), 4u);
    EXPECT_NEAR(*read.number(read.value(clock, "earliest_arrival")), std::stod(row[0]), 1e-3);
    EXPECT_NEAR(*read.number(read.value(clock, "latest_arrival")), std::stod(row[1]), 1e-3);
    EXPECT_NEAR(*read.number(read.value(clock, "skew")), std::stod(row[2]), 1e-3);
    EXPECT_EQ(read.number(read.value(clock, "sinks")), std::stod(row[3]));
    // Kept with the timing, and so worked out again after a change.
    const auto latest = read.number(read.value(clock, "latest_arrival"));
    f.sdc({"set_timing_derate -late 1.5 [get_cells ckb]"});
    EXPECT_GT(read.number(read.value(clock, "latest_arrival")), latest);
    f.undo();
    EXPECT_EQ(read.number(read.value(clock, "latest_arrival")), latest);
    // One that gets to nothing, and one of a mode that isn't timed.
    f.sdc({"create_clock -name virtual -period 1"});
    f.second("off");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    le::StaClockId other, nowhere;
    {
        le::ext::WriteView view = f.session.write("off");
        other = view.root().get_sta_mode_clocks(f.mode).front();
        view.root().for_each_sta_clock_id([&](le::StaClockId id) { nowhere = view.root().get_sta_clock(id)->name == "virtual" ? id : nowhere; });
        ASSERT_TRUE(view.update_sta_scenario(sta::model::active_scenarios(view.root()).back(), {.active = false}));
    }
    for (const char *name : {"sinks", "skew", "earliest_arrival", "latest_arrival"})
    {
        EXPECT_FALSE(read.value(other, name)) << name;
        EXPECT_FALSE(read.value(nowhere, name)) << name;
        EXPECT_TRUE(read.value(clock, name)) << name;
    }
}

// The current scenario's; without one, the worst of the active ones.
TEST(TimingProperties, OfWhichScenario)
{
    TextReports f("reg2reg");
    constrain(f);
    const le::StaScenarioId first = f.scenario, second = f.second("slow");
    f.sdc({"create_clock -name clk -period 0.1 [get_ports clk]", "set_input_delay 0.05 -clock clk [get_ports a]", "set_input_transition 0.05 [get_ports a]"});
    const TimingResults r = updated(f);
    const Pin d = *r.pin("r1/D");
    const Reader read{f};
    const auto slack = [&] { return read.number(read.pin("r1/D", "sta_setup_slack")); };
    const auto slew = [&](const char *kind) { return read.number(read.pin("r1/D", std::string("sta_") + kind + "_slew_rise")); };
    const auto a = r.slack(d, Analysis::setup, first), b = r.slack(d, Analysis::setup, second);
    ASSERT_NE(a, b);
    expect_same(slack(), std::min(a, b), ns, "both");
    EXPECT_NEAR(*slew("setup"), 0.05, 1e-6);
    EXPECT_NEAR(*slew("hold"), 0.02, 1e-6);
    const auto use = [&](le::StaScenarioId id) { ASSERT_TRUE(f.session.write().set_current_sta_scenario(id)); };
    use(first);
    expect_same(slack(), a, ns, "first");
    EXPECT_NEAR(*slew("setup"), 0.02, 1e-6);
    // Each scenario's own totals, whichever is current.
    expect_same(read.number(read.value(second, "setup_worst_slack")), r.summary(Analysis::setup, second).worst, ns, "second");
    use(second);
    expect_same(slack(), b, ns, "second");
    // One that isn't active has no totals unless it is current.
    ASSERT_TRUE(f.session.write("off").update_sta_scenario(second, {.active = false}));
    EXPECT_TRUE(read.value(second, "setup_worst_slack"));
    expect_same(slack(), b, ns, "still current");
    use(first);
    EXPECT_FALSE(read.value(second, "setup_worst_slack"));
    // Without a current one, the active ones: the change is seen both ways.
    ASSERT_TRUE(f.session.write("delete").delete_sta_scenario(first));
    EXPECT_FALSE(slack());
    ASSERT_TRUE(f.session.write("on").update_sta_scenario(second, {.active = true}));
    expect_same(slack(), b, ns, "the one left");
}

// In a hierarchy each place has its own; block pins have none.
TEST(TimingProperties, InTheHierarchy)
{
    TextReports f("hier");
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.05 -clock clk [get_ports d]", "set_output_delay 0.05 -clock clk [all_outputs]"});
    const auto [paths, steps] = expect_api_and_paths(f);
    EXPECT_GT(paths, 3);
    const Reader read{f};
    const auto a = read.number(read.pin("u_mid1/u_leaf/u_inv/A", "sta_setup_slack")), b = read.number(read.pin("u_mid2/u_leaf/u_inv/A", "sta_setup_slack"));
    ASSERT_TRUE(a && b);
    EXPECT_NE(*a, *b);
    const auto at = f.netlist->pin_occurrence(f.netlist->find_pin("u_mid1/u_leaf/u_inv/A"));
    // Without a place it is in the one Layout Engine names it in.
    const auto somewhere = read.number(read.value(at.id, "sta_setup_slack"));
    EXPECT_TRUE(somewhere == a || somewhere == b);
    le::PinId block;
    le::PortId inner;
    {
        const le::ext::ReadView view = f.session.read();
        const le::InstanceId mid = view.root().get_instance_by_name(f.schematic, "u_mid1");
        block = view.root().get_pin_by_name(mid, "d");
        inner = view.root().get_schematic_ports(view.root().get_design_schematic(view.root().get_instance(mid)->reference_design)).front();
        EXPECT_FALSE(*view.property(mid, ".sta_setup_slack"));
        EXPECT_FALSE(*view.property(inner, ".sta_setup_slack", {{mid}}));
        EXPECT_FALSE(*view.property(inner, ".sta_setup_slack"));
        // A block's net is the one it is part of.
        const le::NetId net = view.root().get_net_by_name(view.root().get_design_schematic(view.root().get_instance(mid)->reference_design), "d");
        const auto part = view.property(net, ".sta_setup_slack", {{mid}}), whole = view.property(view.root().get_net_by_name(f.schematic, "d"), ".sta_setup_slack");
        ASSERT_TRUE(*part && *whole);
        EXPECT_EQ((*part)->double_value, (*whole)->double_value);
    }
    EXPECT_FALSE(read.value(block, "sta_setup_slack"));
}

// The timing kept between reads depends on these, each changed alone.
TEST(TimingProperties, FollowEveryChange)
{
    struct Change
    {
        const char *what;
        std::function<void(Rows &)> make;
        bool undoable = true;
    };
    const Change changes[] = {
        {"a constraint", [](Rows &f) { f.sdc({"set_input_delay 0.7 -clock c [get_ports a]"}); }},
        {"the netlist", [](Rows &f)
         {
             le::ext::WriteView view = f.session.write("buffer");
             f.buffer(view, "extra", "v", {{"u2", "A"}});
         }},
        {"a cell's size", [](Rows &f) { f.swap("u2", "INV_X2"); }},
        {"parasitics", [](Rows &f)
         {
             le::ext::WriteView view = f.session.write("less");
             std::vector<le::NetParasiticsId> all;
             view.root().for_each_net_parasitics_id([&](le::NetParasiticsId id) { all.push_back(id); });
             for (const le::NetParasiticsId id : all)
                 ASSERT_TRUE(view.delete_net_parasitics(id));
         },
         false},
        {"an option", [](Rows &f)
         {
             le::ext::WriteView view = f.session.write("option");
             ASSERT_TRUE(sta::model::set_option(view, "transition_lower_pct", "20"));
         }},
        {"the scenario", [](Rows &f) { ASSERT_TRUE(f.session.write("off").update_sta_scenario(f.scenario, {.setup = false})); }},
        {"the corner", [](Rows &f)
         {
             le::ext::WriteView view = f.session.write("corner");
             ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.corner = *view.create_sta_corner(sta::model::default_corner("other"))}));
         }},
        {"the libraries", [](Rows &f)
         {
             le::ext::WriteView view = f.session.write("library");
             ASSERT_TRUE(view.delete_liberty_library(f.libraries->libraries().front()->id()));
         },
         false},
    };
    for (const Change &c : changes)
    {
        SCOPED_TRACE(c.what);
        Rows f;
        f.sdc({"set_input_delay 0.1 -clock c [get_ports {a b}]", "set_output_delay 1 -clock c [all_outputs]"});
        const Reader read{f};
        const auto slack = [&] { return read.number(read.value(f.netlist->pins()[f.netlist->find_pin("ya")].port, "sta_setup_slack")); };
        const auto before = slack();
        ASSERT_TRUE(before);
        c.make(f);
        const auto after = slack();
        const std::string what = c.what;
        if (what == "the corner")
        {
            // It times the same until it names another RC corner.
            EXPECT_EQ(after, before);
            const auto other = sta::model::find_corner(f.session.read().root(), "other");
            ASSERT_TRUE(f.session.write("typ").update_sta_corner(*other, {.rc_corner = "nope"}));
            EXPECT_FALSE(slack());
            ASSERT_TRUE(f.session.write().undo());
        }
        else
            EXPECT_NE(after, before);
        // As timing worked out now says.
        if (const auto now = Timing::of(f.session.handle()).update())
        {
            const auto now_slack = now->slack(*now->pin("ya"), Analysis::setup);
            expect_same(after, now_slack, ns, "now");
        }
        else
            EXPECT_FALSE(after);
        if (c.undoable)
        {
            ASSERT_TRUE(f.session.write().undo());
            EXPECT_EQ(slack(), before);
        }
    }
}

// Which design is timed, and the units, aren't changes of the database.
TEST(TimingProperties, FollowTheCurrentDesignAndUnits)
{
    TextReports f("hier");
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.05 -clock clk [get_ports d]", "set_output_delay 0.05 -clock clk [all_outputs]"});
    const Reader read{f};
    le::PortId port, inner;
    le::SchematicId mid;
    {
        const le::ext::ReadView view = f.session.read();
        port = view.root().get_port_by_name(f.schematic, "d");
        mid = view.root().get_design_schematic(view.root().get_instance(view.root().get_instance_by_name(f.schematic, "u_mid1"))->reference_design);
        inner = view.root().get_port_by_name(mid, "d");
    }
    const auto slack = read.number(read.value(port, "sta_setup_slack"));
    ASSERT_TRUE(slack);
    EXPECT_FALSE(read.value(inner, "sta_capacitance"));
    ASSERT_TRUE(f.session.write().set_current_schematic(mid));
    EXPECT_TRUE(read.value(inner, "sta_capacitance"));
    EXPECT_FALSE(read.value(port, "sta_setup_slack"));
    ASSERT_TRUE(f.session.write().set_current_schematic(f.schematic));
    EXPECT_EQ(read.number(read.value(port, "sta_setup_slack")), slack);
    {
        le::ext::WriteView view = f.session.write("units");
        le::UserUnits units = view.user_units();
        units.time = 1e-12;
        ASSERT_TRUE(view.set_user_units(units));
    }
    EXPECT_NEAR(*read.number(read.value(port, "sta_setup_slack")), *slack * 1000, 1e-9);
}

// No scenario: nothing is timed. Timing that fails gives no value, and is said once.
TEST(TimingProperties, WithoutTiming)
{
    {
        SdcFixture f("reg2reg");
        const Reader read{f};
        EXPECT_FALSE(read.pin("r1/D", "sta_setup_slack"));
        EXPECT_FALSE(read.net("n1", "sta_capacitance"));
        EXPECT_FALSE(read.instance("g1", "sta_liberty_cell"));
        le::ext::ExtensionContext ctx{f.session.handle(), "sta"};
        const auto engine = sta::existing_engine(ctx);
        EXPECT_FALSE(engine && engine->linked_netlist());
    }
    TextReports f("reg2reg");
    constrain(f);
    const Reader read{f};
    EXPECT_TRUE(read.pin("r1/D", "sta_setup_slack"));
    EXPECT_EQ(f.reported("STA-SRC-014"), 0u);
    f.sdc({"set_input_delay 0.1 -clock clk [get_ports a]"});
    {
        le::ext::WriteView view = f.session.write("another clock");
        for (const le::StaIoDelayId id : std::vector(view.root().get_sta_mode_io_delays(f.mode)))
            ASSERT_TRUE(view.update_sta_io_delay(id, {.clock = "nope"}));
    }
    for (const char *pin : {"r1/D", "r2/D", "r3/D"})
        EXPECT_FALSE(read.pin(pin, "sta_setup_slack"));
    EXPECT_FALSE(read.value(f.scenario, "setup_worst_slack"));
    EXPECT_EQ(f.reported("STA-SRC-014"), 1u);
    f.undo();
    EXPECT_TRUE(read.pin("r1/D", "sta_setup_slack"));
}

// `report_properties` shows them, and the analysis' version grows with each change.
TEST(TimingProperties, ListedWithTheOthers)
{
    TextReports f("reg2reg");
    constrain(f);
    std::set<std::string> names;
    {
        const le::ext::ReadView view = f.session.read();
        for (const le::PropertyValue &p : view.properties(f.netlist->pin_occurrence(f.netlist->find_pin("r3/D")).id))
            names.insert(p.name);
    }
    for (const char *name : {"sta_setup_slack", "sta_setup_arrival", "sta_setup_required", "sta_hold_slack", "sta_setup_slew_rise", "sta_ends_paths", "sta_liberty_pin", "sta_capacitance"})
        EXPECT_TRUE(names.contains(name)) << name;
    f.option("transition_lower_pct", "20");
    const Reader read{f};
    le::StaAnalysisId analysis;
    f.session.read().root().for_each_sta_analysis_id([&](le::StaAnalysisId id) { analysis = id; });
    const auto version = [&] { return *read.number(read.value(analysis, "timing_version")); };
    const double before = version();
    EXPECT_EQ(version(), before);
    f.sdc({"set_input_delay 0.1 -clock clk [get_ports a]"});
    EXPECT_GT(version(), before);
}

// The timing they were read from is let go of at the next edit, for the update to use its memory.
TEST(TimingProperties, KeepNothingPastAnEdit)
{
    TextReports f("reg2reg");
    constrain(f);
    const Reader read{f};
    std::weak_ptr<const sta::search::Slacks> slacks;
    EXPECT_TRUE(read.pin("r3/D", "sta_setup_slack"));
    {
        const le::ext::ReadView view = f.session.read();
        slacks = *f.engine->slacks(view, f.scenario);
    }
    const long held = slacks.use_count();
    f.sdc({"set_input_delay 0.1 -clock clk [get_ports a]"});
    EXPECT_LT(slacks.use_count(), held);
}

TEST(TimingProperties, ReadFromSeveralThreads)
{
    TextReports f("reg2reg");
    constrain(f);
    const Reader read{f};
    const auto expected = read.number(read.pin("r3/D", "sta_setup_slack"));
    for (int round = 0; round < 5; ++round)
    {
        f.sdc({round % 2 ? "set_input_delay 0.05 -clock clk [get_ports a]" : "set_input_delay 0.06 -clock clk [get_ports a]"});
        std::vector<std::optional<double>> found(4);
        std::vector<std::thread> threads;
        for (std::size_t t = 0; t < found.size(); ++t)
            threads.emplace_back([&, t] { found[t] = read.number(read.pin("r3/D", "sta_setup_slack")); });
        for (std::thread &t : threads)
            t.join();
        for (const auto &x : found)
            EXPECT_EQ(x, expected);
    }
}
