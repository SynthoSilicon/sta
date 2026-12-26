// The violations sta_run stores (STA-072): what sta_failures reports of each scenario; and
// Layout Engine's report tables of a snapshot.

#include "report_fixture.hpp"
#include "rows_fixture.hpp"

#include "report/failures.hpp"
#include "report/table.hpp"
#include "results/report_tables.hpp"
#include "results/snapshot.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <format>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    using namespace sta::test;
    using Args = std::vector<std::string>;
    using Kind = le::StaViolationKind;

    // What sta_failures calls them.
    const std::map<Kind, std::string> kind_names{{Kind::SETUP, "setup"},
                                                 {Kind::RECOVERY, "recovery"},
                                                 {Kind::CLOCK_GATING_SETUP, "clock gating setup"},
                                                 {Kind::DATA_SETUP, "data setup"},
                                                 {Kind::NOCHANGE_SETUP, "no-change setup"},
                                                 {Kind::HOLD, "hold"},
                                                 {Kind::REMOVAL, "removal"},
                                                 {Kind::CLOCK_GATING_HOLD, "clock gating hold"},
                                                 {Kind::DATA_HOLD, "data hold"},
                                                 {Kind::NOCHANGE_HOLD, "no-change hold"},
                                                 {Kind::HIGH_PULSE_WIDTH, "high pulse width"},
                                                 {Kind::LOW_PULSE_WIDTH, "low pulse width"},
                                                 {Kind::PERIOD, "minimum period"},
                                                 {Kind::SKEW, "largest skew"},
                                                 {Kind::MAX_TRANSITION, "max_transition"},
                                                 {Kind::MAX_CAPACITANCE, "max_capacitance"},
                                                 {Kind::MIN_CAPACITANCE, "min_capacitance"},
                                                 {Kind::MAX_FANOUT, "max_fanout"},
                                                 {Kind::GLITCH_LOW_UP, "low_up glitch"},
                                                 {Kind::GLITCH_HIGH_DOWN, "high_down glitch"},
                                                 {Kind::GLITCH_HIGH_UP, "high_up glitch"},
                                                 {Kind::GLITCH_LOW_DOWN, "low_down glitch"}};

    template <typename Fixture>
    le::StaSnapshotId update(Fixture &f, const Args &args = {})
    {
        const auto made = sta::results::run(f.ctx, *f.engine, args);
        EXPECT_TRUE(made) << (made ? "" : made.error().text);
        return made.value_or(le::StaSnapshotId{});
    }
    template <typename Fixture>
    std::vector<le::StaViolationData> violations(Fixture &f, le::StaSnapshotId id)
    {
        const le::ext::ReadView view = f.session.read();
        std::vector<le::StaViolationData> out;
        for (const le::StaViolationId v : view.root().get_sta_snapshot_violations(id))
            out.push_back(*view.root().get_sta_violation(v));
        return out;
    }
    std::size_t of_kind(const std::vector<le::StaViolationData> &all, Kind kind) { return static_cast<std::size_t>(std::ranges::count(all, kind, &le::StaViolationData::kind)); }

    // Compares a scenario's violations with what sta_failures says of it; gives their kinds.
    template <typename Fixture>
    std::set<Kind> expect_as_reported(Fixture &f, le::StaSnapshotId id, le::StaScenarioId scenario)
    {
        const std::vector<le::StaViolationData> all = violations(f, id);
        const le::ext::ReadView view = f.session.read();
        const std::string name = view.root().get_sta_scenario(scenario)->name;
        const auto made = sta::report::failures(*f.engine, view, Args{"-scenarios", name, "-count", "100000", "-digits", "7"}, "today");
        EXPECT_TRUE(made) << (made ? "" : made.error().text);
        const std::string text = made.value_or("");
        std::set<Kind> out;
        for (const auto &[kind, title] : kind_names)
        {
            std::vector<le::StaViolationData> here;
            std::ranges::copy_if(all, std::back_inserter(here), [&](const auto &v) { return v.kind == kind && v.scenario == scenario; });
            const std::string named = "\n" + (title.ends_with(" glitch") ? title.substr(0, title.size() - 7) : title) + ": ";
            const std::size_t at = text.find(named);
            const std::string section = at == std::string::npos ? "" : text.substr(at + 1, text.find("\n\n", at) - at);
            EXPECT_EQ(section.empty(), here.empty()) << title << "\n" << text;
            if (here.empty())
                continue;
            out.insert(kind);
            EXPECT_TRUE(text.contains(std::format("{}{} fail", named, here.size()))) << title << " " << here.size() << "\n" << text;
            EXPECT_TRUE(std::ranges::is_sorted(here, {}, &le::StaViolationData::slack)) << title;
            for (const le::StaViolationData &v : here)
            {
                EXPECT_LT(v.slack, 0);
                EXPECT_NE(v.pin.id.valid(), v.port.valid());
                EXPECT_EQ(v.actual.has_value(), v.limit.has_value());
                const std::string slack = sta::report::number(v.slack, kind == Kind::MAX_FANOUT ? 0 : 7);
                bool found = false;
                for (const auto &words : lines(section, v.name))
                    found = found || (words.front() == slack && std::ranges::contains(words, v.name));
                EXPECT_TRUE(found) << title << " " << slack << " " << v.name << "\n" << section;
                if (v.limit)
                    EXPECT_NEAR(kind == Kind::MIN_CAPACITANCE || (kind >= Kind::HIGH_PULSE_WIDTH && kind <= Kind::PERIOD) ? *v.actual - *v.limit : *v.limit - *v.actual, v.slack, 1e-9);
            }
        }
        return out;
    }

    const char *const gates = R"(
module gates (clk, d, e, y, z);
  input clk, d, e;
  output y, z;
  wire k, a, b, m, g;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  DFF_X1 r2 (.D(d), .CK(k), .Q(b));
  INV_X1 i (.A(b), .Z(m));
  BUF_X1 u (.A(a), .Z(y));
  BUF_X1 v (.A(m), .Z(z));
  NAND2_X1 n (.A(k), .B(a), .Z(g));
  DFF_X1 r3 (.D(e), .CK(g));
endmodule
)";

    void constrain(TextReports &f)
    {
        f.sdc({"create_clock -name clk -period 0.25 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.05 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]",
               "set_output_delay 0.1 -clock clk [get_ports out]", "set_max_fanout 2 [current_design]", "set_min_pulse_width -high 0.2 [get_clocks clk]"});
    }
    void option(sta::test::Clocks &f, const char *name, const char *value)
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, name, value));
    }
}

TEST(Violations, AsTheReportSays)
{
    TextReports f("reg2reg");
    constrain(f);
    EXPECT_EQ(expect_as_reported(f, update(f), f.scenario), (std::set{Kind::SETUP, Kind::REMOVAL, Kind::HIGH_PULSE_WIDTH, Kind::MAX_FANOUT}));
    f.sdc({"set_max_transition 0.01 [current_design]", "set_max_capacitance 0.0001 [current_design]", "set_min_capacitance 1 [current_design]", "set_min_pulse_width -low 0.3 [get_clocks clk]"});
    const auto kinds = expect_as_reported(f, update(f), f.scenario);
    for (const Kind k : {Kind::MAX_TRANSITION, Kind::MAX_CAPACITANCE, Kind::MIN_CAPACITANCE, Kind::LOW_PULSE_WIDTH})
        EXPECT_TRUE(kinds.contains(k)) << kind_names.at(k);

    TextReports g("gates", gates);
    g.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_data_check -from [get_pins v/A] -to [get_pins u/A] -setup 0.4",
           "set_data_check -from [get_pins v/A] -to [get_pins u/A] -hold 0.4", "set_clock_gating_check -setup 0.3 -hold 0.3",
           "set_input_delay 0.1 -clock clk [concat [get_ports d] [get_ports e]]"});
    const auto more = expect_as_reported(g, update(g), g.scenario);
    for (const Kind k : {Kind::DATA_SETUP, Kind::DATA_HOLD, Kind::CLOCK_GATING_SETUP, Kind::CLOCK_GATING_HOLD})
        EXPECT_TRUE(more.contains(k)) << kind_names.at(k);
}

// Each scenario has its own, also of the same endpoint.
TEST(Violations, OfEachScenario)
{
    TextReports f("reg2reg");
    constrain(f);
    const le::StaScenarioId first = f.scenario;
    const le::StaScenarioId second = f.second("slower");
    f.sdc({"create_clock -name clk -period 0.24 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.05 -clock clk [get_ports a]"});
    const le::StaSnapshotId id = update(f);
    EXPECT_TRUE(expect_as_reported(f, id, first).contains(Kind::SETUP));
    EXPECT_TRUE(expect_as_reported(f, id, second).contains(Kind::SETUP));
    // Its limits are off, as the report says.
    ASSERT_TRUE(f.session.write("off").update_sta_scenario(first, {.drv = false}));
    const auto kinds = expect_as_reported(f, update(f), first);
    EXPECT_FALSE(kinds.contains(Kind::MAX_FANOUT));
    EXPECT_TRUE(kinds.contains(Kind::HIGH_PULSE_WIDTH));
}

TEST(Violations, OfGlitches)
{
    Rows f;
    // Weak drivers a long way off.
    f.wire("v", "u1/Z", "u2/A", f.neighbour, 60, 20000);
    option(f, "glitches", "true");
    option(f, "glitch_min_height", "0.01");
    const le::StaSnapshotId id = update(f);
    const auto all = violations(f, id);
    const le::ext::ReadView view = f.session.read();
    std::size_t seen = 0;
    for (const le::StaViolationData &v : all)
        if (v.glitch.valid())
        {
            ++seen;
            const le::StaGlitchData &g = *view.root().get_sta_glitch(v.glitch);
            EXPECT_EQ(v.name, g.receiver);
            EXPECT_EQ(v.net_name, g.net_name);
            EXPECT_EQ(v.unit, "V");
            EXPECT_DOUBLE_EQ(v.slack, g.slack);
            EXPECT_DOUBLE_EQ(*v.actual, g.height);
            EXPECT_DOUBLE_EQ(*v.limit, g.limit);
            EXPECT_EQ(static_cast<int>(v.kind) - static_cast<int>(Kind::GLITCH_LOW_UP), static_cast<int>(g.type));
        }
    EXPECT_GT(seen, 0u);
    EXPECT_EQ(seen, view.root().get_sta_snapshot_glitches(id).size());
}

// A violation refers to the endpoint's worst path of its kind, when that is stored.
TEST(Violations, ReferToTheirPath)
{
    TextReports f("reg2reg");
    constrain(f);
    const auto paths = [&](const Args &args)
    {
        std::size_t with = 0;
        const auto all = violations(f, update(f, args));
        const le::ext::ReadView view = f.session.read();
        for (const le::StaViolationData &v : all)
        {
            if (!v.path.valid())
                continue;
            ++with;
            const le::StaPathData &p = *view.root().get_sta_path(v.path);
            EXPECT_EQ(p.end, v.name);
            EXPECT_NEAR(p.slack / ns, v.slack, 1e-9);
            EXPECT_EQ(p.scenario, v.scenario);
            EXPECT_EQ(p.check == le::StaPathCheck::SETUP, v.kind <= Kind::NOCHANGE_SETUP);
        }
        EXPECT_EQ(of_kind(all, Kind::SETUP), 1u);
        EXPECT_EQ(of_kind(all, Kind::REMOVAL), 2u);
        return with;
    };
    EXPECT_EQ(paths({"-count", "20", "-per_endpoint", "5"}), 3u);
    EXPECT_EQ(paths({"-check", "hold"}), 2u);
    EXPECT_EQ(paths({"-no_paths", "-max_violations", "100"}), 0u);
    // A better one to the same endpoint isn't it.
    EXPECT_EQ(paths({"-check", "setup", "-from", "a", "-count", "20"}), 0u);
}

// One of a clock's pulse, period or skew refers to that check, when it is stored.
TEST(Violations, ReferToTheirClockCheck)
{
    TextReports f("reg2reg");
    constrain(f);
    const auto checks = [&](const Args &args)
    {
        std::size_t with = 0;
        const auto all = violations(f, update(f, args));
        const le::ext::ReadView view = f.session.read();
        for (const le::StaViolationData &v : all)
        {
            if (!v.clock_check.valid())
                continue;
            ++with;
            EXPECT_FALSE(v.path.valid());
            const le::StaClockCheckData &c = *view.root().get_sta_clock_check(v.clock_check);
            EXPECT_EQ(c.end, v.name);
            EXPECT_NEAR(c.slack / ns, v.slack, 1e-9);
            EXPECT_EQ(c.scenario, v.scenario);
            EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(v.kind) - static_cast<int>(Kind::HIGH_PULSE_WIDTH));
        }
        EXPECT_EQ(of_kind(all, Kind::HIGH_PULSE_WIDTH), 3u);
        return with;
    };
    EXPECT_EQ(checks({"-count", "20"}), 3u);
    EXPECT_EQ(checks({"-count", "2"}), 2u);
    EXPECT_EQ(checks({"-check", "setup"}), 0u);
    EXPECT_EQ(checks({"-no_paths", "-max_violations", "100"}), 0u);
}

TEST(Violations, AsManyAsAskedFor)
{
    TextReports f("reg2reg");
    constrain(f);
    const auto all = violations(f, update(f));
    const std::size_t pulses = of_kind(all, Kind::HIGH_PULSE_WIDTH);
    ASSERT_EQ(pulses, 3u);
    const auto some = violations(f, update(f, {"-max_violations", "2"}));
    EXPECT_EQ(of_kind(some, Kind::HIGH_PULSE_WIDTH), 2u);
    EXPECT_EQ(of_kind(some, Kind::SETUP), 1u);
    EXPECT_EQ(some.front().slack, all.front().slack);
    option(f, "max_violations", "1");
    const le::StaSnapshotId id = update(f);
    EXPECT_EQ(of_kind(violations(f, id), Kind::HIGH_PULSE_WIDTH), 1u);
    EXPECT_EQ(f.session.read().root().get_sta_snapshot(id)->max_violations, 1);
    EXPECT_TRUE(violations(f, update(f, {"-max_violations", "0"})).empty());
    // A quick update has none unless they are asked for.
    const le::StaSnapshotId quick = update(f, {"-no_paths"});
    EXPECT_TRUE(violations(f, quick).empty());
    EXPECT_EQ(f.session.read().root().get_sta_snapshot(quick)->max_violations, 0);
    EXPECT_EQ(violations(f, update(f, {"-max_violations", "9"})).size(), all.size());
    const auto refused = sta::results::run(f.ctx, *f.engine, Args{"-max_violations", "-1"});
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().id, "STA-RPT-001");
}

// What only the limits, pulses and glitches depend on makes them stale too, each
// changed on its own; and the next update has other violations.
TEST(Violations, AreStaleAfterAChange)
{
    struct Change
    {
        const char *what;
        std::function<void(TextReports &)> make;
        Kind kind;
    };
    const Change changes[] = {
        {"set_max_transition", [](TextReports &f) { f.sdc({"set_max_transition 0.001 [current_design]"}); }, Kind::MAX_TRANSITION},
        {"set_max_capacitance", [](TextReports &f) { f.sdc({"set_max_capacitance 0.0001 [current_design]"}); }, Kind::MAX_CAPACITANCE},
        {"set_min_capacitance", [](TextReports &f) { f.sdc({"set_min_capacitance 1 [current_design]"}); }, Kind::MIN_CAPACITANCE},
        {"set_max_fanout", [](TextReports &f) { f.sdc({"set_max_fanout 1 [current_design]"}); }, Kind::MAX_FANOUT},
        {"set_fanout_load", [](TextReports &f) { f.sdc({"set_fanout_load 30 [get_ports out]"}); }, Kind::MAX_FANOUT},
        {"set_port_fanout_number", [](TextReports &f) { f.sdc({"set_port_fanout_number 40 [get_ports out]"}); }, Kind::MAX_FANOUT},
        {"set_min_pulse_width", [](TextReports &f) { f.sdc({"set_min_pulse_width -low 0.3 [get_clocks clk]"}); }, Kind::LOW_PULSE_WIDTH},
        {"the scenario's limits off", [](TextReports &f) { ASSERT_TRUE(f.session.write("drv").update_sta_scenario(f.scenario, {.drv = false})); }, Kind::MAX_FANOUT},
        {"a library pin's limit",
         [](TextReports &f)
         {
             le::ext::WriteView view = f.session.write("library");
             std::vector<le::LibertyPinId> pins;
             view.root().for_each_liberty_pin_id([&](le::LibertyPinId id) { pins.push_back(id); });
             for (const le::LibertyPinId id : pins)
                 ASSERT_TRUE(view.update_liberty_pin(id, {.max_transition = 1e-15}));
         },
         Kind::MAX_TRANSITION},
    };
    for (const Change &c : changes)
    {
        SCOPED_TRACE(c.what);
        TextReports f("reg2reg");
        constrain(f);
        const auto stale = [&](le::StaSnapshotId id)
        {
            const le::ext::ReadView view = f.session.read();
            return sta::results::stale(*f.engine, view, *view.root().get_sta_snapshot(id));
        };
        const auto seen = [&](le::StaSnapshotId id)
        {
            std::vector<std::tuple<std::string, double, double>> out;
            for (const le::StaViolationData &v : violations(f, id))
                if (v.kind == c.kind)
                    out.emplace_back(v.name, v.actual.value(), v.limit.value());
            return out;
        };
        const le::StaSnapshotId id = update(f, {"-keep"});
        const auto before = seen(id);
        EXPECT_FALSE(stale(id));
        c.make(f);
        EXPECT_TRUE(stale(id));
        const le::StaSnapshotId next = update(f);
        EXPECT_FALSE(stale(next));
        EXPECT_NE(seen(next), before);
        EXPECT_EQ(seen(id), before);
    }
}

// The numbers are in the units of the session then.
TEST(Violations, KeepTheirUnit)
{
    TextReports f("reg2reg");
    constrain(f);
    const auto first = violations(f, update(f));
    EXPECT_EQ(first.front().unit, "ns");
    {
        le::ext::WriteView view = f.session.write("units");
        le::UserUnits units = view.user_units();
        units.time = 1e-12;
        view.set_user_units(units);
    }
    const auto then = violations(f, update(f));
    EXPECT_EQ(then.front().unit, "ps");
    EXPECT_NEAR(then.front().slack, first.front().slack * 1000, 1e-6);
}

namespace
{
    struct Tabled : TextReports
    {
        Tabled() : TextReports("reg2reg") { constrain(*this); }

        std::string write(const Args &args = {})
        {
            const auto made = sta::results::write_report_tables(ctx, args);
            return made ? "" : made.error().id;
        }
        std::map<std::string, le::ReportTableData> tables()
        {
            const le::ext::ReadView view = session.read();
            std::map<std::string, le::ReportTableData> out;
            view.root().for_each_report_table_id([&](le::ReportTableId id) { out.emplace(view.root().get_report_table(id)->name, *view.root().get_report_table(id)); });
            return out;
        }
    };
}

TEST(ReportTables, HoldTheSnapshot)
{
    Tabled f;
    EXPECT_EQ(f.write(), "STA-RPT-008");
    const le::StaSnapshotId id = update(f, {"-count", "3"});
    EXPECT_EQ(f.write(), "");
    const auto all = f.tables();
    ASSERT_EQ(all.size(), 3u);
    const le::ext::ReadView view = f.session.read();
    const le::Root &root = view.root();
    for (const auto &[name, t] : all)
    {
        EXPECT_EQ(t.source, "sta");
        EXPECT_TRUE(t.description->ends_with(": update_1, by sta_run -count 3")) << *t.description;
        for (const le::ReportRow &row : t.rows)
            EXPECT_EQ(row.cells.size(), t.columns.size()) << name;
    }
    const le::ReportTableData &summary = all.at("sta_summary"), &failures = all.at("sta_failures"), &paths = all.at("sta_paths");
    EXPECT_EQ(summary.rows.size(), root.get_sta_snapshot_summaries(id).size());
    EXPECT_EQ(paths.rows.size(), root.get_sta_snapshot_paths(id).size());
    EXPECT_EQ(failures.rows.size(), root.get_sta_snapshot_violations(id).size());
    EXPECT_EQ(summary.columns[3].units, "ns");
    const auto failing = [](const le::ReportTableData &t) { return std::ranges::count(t.rows, "fail", &le::ReportRow::status); };
    EXPECT_EQ(failing(summary), 3); // setup and high pulse width in clk, removal in auto_async
    EXPECT_EQ(failing(failures), static_cast<std::ptrdiff_t>(failures.rows.size()));
    EXPECT_EQ(failing(paths), 3);
    const le::StaViolationData &worst = *root.get_sta_violation(root.get_sta_snapshot_violations(id).front());
    EXPECT_EQ(failures.rows.front().cells, (std::vector<std::string>{"default", "setup", sta::report::number(worst.slack, 6), "", "", "ns", "r3/D", worst.net_name}));
}

// One undo step, which replaces only its own tables.
TEST(ReportTables, ReplaceTheirOwn)
{
    Tabled f;
    ASSERT_TRUE(f.session.write("other").create_report_table({.name = "drc", .source = "checker", .columns = {{.name = "a", .type = le::ReportColumnType::STRING, .units = {}}}}));
    const le::StaSnapshotId first = update(f, {"-keep"});
    ASSERT_EQ(f.write(), "");
    f.sdc({"set_min_pulse_width -high 0 [get_clocks clk]", "set_max_fanout 100 [current_design]"});
    update(f);
    EXPECT_EQ(f.tables().at("sta_failures").rows.size(), violations(f, first).size());
    ASSERT_EQ(f.write(), "");
    const auto now = f.tables();
    EXPECT_EQ(now.size(), 4u);
    EXPECT_LT(now.at("sta_failures").rows.size(), violations(f, first).size());
    // The one named, not the newest.
    const std::string token = f.session.read().format_token(first);
    ASSERT_EQ(f.write({token}), "");
    EXPECT_EQ(f.tables().at("sta_failures").rows.size(), violations(f, first).size());
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(f.tables().at("sta_failures").rows, now.at("sta_failures").rows);
    ASSERT_TRUE(f.session.write().redo());
    EXPECT_EQ(f.tables().at("sta_failures").rows.size(), violations(f, first).size());
    EXPECT_EQ(f.write({"sta_scenario:default"}), "STA-RPT-003");
    EXPECT_EQ(f.write({"nothing"}), "STA-RPT-003");
}

// Another's table with the name stays, and so do the old ones.
TEST(ReportTables, RefusedAsAWhole)
{
    Tabled f;
    update(f);
    ASSERT_TRUE(f.session.write("other").create_report_table({.name = "sta_paths", .source = "mine", .columns = {{.name = "a", .type = le::ReportColumnType::STRING, .units = {}}}}));
    EXPECT_EQ(f.write(), "STA-RPT-009");
    const auto all = f.tables();
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all.at("sta_paths").source, "mine");
}

// A snapshot outlives its scenario.
TEST(ReportTables, OfAScenarioThatIsGone)
{
    Tabled f;
    update(f);
    ASSERT_TRUE(f.session.write("delete").delete_sta_scenario(f.scenario));
    EXPECT_EQ(f.write(), "");
    EXPECT_EQ(f.tables().at("sta_failures").rows.front().cells.front(), "");
}
