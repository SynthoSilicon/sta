// The report framework and sta_report_timing (STA-070, plan §5.13.1-2):
// golden reports for each path type and column, increments that add up,
// units, filters, several scenarios, and what is refused.
//
// To write the golden files again after a change you have looked at:
//   sta_tests --gtest_also_run_disabled_tests --gtest_filter='*WriteGoldenReports'

#include "search_fixture.hpp"

#include "model/analysis.hpp"
#include "report/formatter.hpp"
#include "report/timing.hpp"
#include "report/version.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <regex>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;
    using sta::report::Column;
    using sta::report::Table;

    struct Reports : Clocks
    {
        using Clocks::Clocks;

        sta::Result<std::string> run_report(const std::vector<std::string> &args)
        {
            le::ext::ReadView view = session.read();
            return sta::report::report_timing(*engine, view, args, "2026-01-02 03:04:05");
        }
        std::string report(const std::vector<std::string> &args)
        {
            auto text = run_report(args);
            EXPECT_TRUE(text) << (text ? "" : text.error().text);
            return text ? *text : "";
        }
        std::string refused(const std::vector<std::string> &args)
        {
            auto text = run_report(args);
            return text ? "" : text.error().id + " " + text.error().text;
        }
        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(sta::model::set_option(view, name, value));
        }
    };

    std::size_t count(const std::string &text, const std::string &what)
    {
        std::size_t n = 0;
        for (std::size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
            ++n;
        return n;
    }

    std::string read(const std::filesystem::path &file)
    {
        std::ifstream in(file);
        std::stringstream out;
        out << in.rdbuf();
        return out.str();
    }

    void constrain_reg2reg(Reports &f)
    {
        f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_clock_uncertainty 0.02 [get_clocks clk]", "set_propagated_clock clk",
               "set_clock_latency -source -early 0.03 clk", "set_clock_latency -source -late 0.05 clk",
               "set_input_delay 0.2 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]", "set_output_delay 0.3 -clock clk [get_ports out]",
               "set_input_transition 0.05 [all_inputs]", "set_load 0.01 [all_outputs]", "set_drive 0.5 [get_ports a]", "set_load 0.002 [get_nets n1]"});
    }
    void constrain_multiclock(Reports &f)
    {
        f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.5 -waveform {0 0.6} [get_ports clk_b]",
               "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]", "set_propagated_clock [all_clocks]",
               "set_clock_latency -source 0.04 clk_a", "set_input_delay 0.1 -clock clk_a [concat [get_ports d] [get_ports sel]]",
               "set_output_delay 0.2 -clock clk_b [get_ports out]", "set_load 0.01 [get_ports out]"});
    }

    // RC along a net: from its driver to each load in turn, `ohms` and 2 fF
    // apart.
    void wire(Reports &f, le::RcCornerId corner, const std::string &net, double ohms, const std::vector<std::string> &pins)
    {
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        for (std::size_t i = 0; i < pins.size(); ++i)
        {
            const std::uint32_t node = rc.add_node();
            const sta::netlist::Index pin = f.netlist->find_pin(pins[i]);
            ASSERT_NE(pin, sta::netlist::none) << pins[i];
            if (f.netlist->pins()[pin].is_port())
                rc.add_port(node, le::OccurrenceOf<le::PortId>{f.netlist->pins()[pin].port, {}});
            else
                rc.add_pin(node, f.netlist->pin_occurrence(pin));
            rc.add_capacitor(node, 2e-15);
            if (i > 0)
                rc.add_resistor(node - 1, node, ohms);
        }
        const auto id = rc.create(view, corner, f.netlist->net_occurrence(f.netlist->find_net(net)), "mock");
        ASSERT_TRUE(id) << id.error();
    }
    void constrain_wires(Reports &f)
    {
        constrain_reg2reg(f);
        const auto corner = f.session.write("corner").create_rc_corner({.name = "typ"});
        ASSERT_TRUE(corner) << corner.error();
        wire(f, *corner, "ck1", 300, {"ckb/Z", "r1/CK", "r2/CK", "r3/CK"});
        wire(f, *corner, "q1", 2000, {"r1/Q", "g1/A", "g2/B"});
        wire(f, *corner, "n2", 1000, {"g2/Z", "r3/D"});
        wire(f, *corner, "out", 1000, {"r3/Q", "out"});
    }

    struct Golden
    {
        const char *name;
        bool multiclock;
        std::vector<std::string> args;
        bool wires = false;
        const char *sdc = nullptr;
    };
    const std::vector<Golden> goldens{
        {"full", false, {}},
        {"full_clock", false, {"-path_type", "full_clock", "-per_group", "-delay_type", "min_max"}},
        {"full_clock_expanded", true, {"-path_type", "full_clock_expanded", "-per_group", "-from", "sta_clock:default/div2", "-delay_type", "min_max"}},
        {"short", false, {"-path_type", "short"}},
        {"end", false, {"-path_type", "end", "-max_paths", "10", "-delay_type", "min_max", "-per_group"}},
        {"summary", true, {"-path_type", "summary", "-max_paths", "4", "-nworst", "2"}},
        {"input_pins", false, {"-input_pins", "-to", "r3/D"}},
        {"nets", false, {"-nets", "-to", "r3/D"}},
        {"transition_time", false, {"-transition_time", "-to", "r3/D"}},
        {"capacitance", false, {"-capacitance", "-to", "r3/D"}},
        {"derate", false, {"-derate", "-to", "r3/D"}},
        {"derates", false, {"-derate", "-path_type", "full_clock", "-to", "r3/D", "-delay_type", "min_max"}, false, "set_timing_derate -late -cell_delay -cell_check 1.1"},
        {"every_column", false, {"-path_type", "full_clock", "-input_pins", "-nets", "-transition_time", "-capacitance", "-derate", "-significant_digits", "5", "-per_group"}},
        {"async", false, {"-group", "**async_default**", "-delay_type", "min_max", "-from", "rst_n"}},
        {"output", false, {"-to", "out", "-delay_type", "min_max"}},
        {"wires", false, {"-path_type", "full_clock", "-input_pins", "-transition_time", "-capacitance"}, true},
        {"multicycle", false, {"-to", "r3/D", "-delay_type", "min_max"}, false, "set_multicycle_path 2 -to [get_pins r3/D]"},
        {"max_delay", true, {"-path_type", "full_clock", "-to", "out"}, false, "set_max_delay 0.7 -to [get_ports out]"},
        {"max_delay_no_latency", true, {"-path_type", "full_clock", "-to", "out"}, false, "set_max_delay 0.7 -ignore_clock_latency -to [get_ports out]"},
        {"path_group", false, {"-group", "mine"}, false, "group_path -name mine -to [get_pins r3/D]"},
    };
    std::filesystem::path golden_file(const Golden &g) { return data_dir / "reports" / (std::string(g.name) + ".rpt"); }

    std::string make(const Golden &g)
    {
        Reports f(g.multiclock ? "multiclock" : "reg2reg");
        g.multiclock ? constrain_multiclock(f) : g.wires ? constrain_wires(f) : constrain_reg2reg(f);
        if (g.sdc)
            f.sdc({g.sdc});
        return f.report(g.args);
    }
}

TEST(ReportFormat, Numbers)
{
    using sta::report::number;
    EXPECT_EQ(number(1.23456, 3), "1.235");
    EXPECT_EQ(number(-0.0001, 3), "0.000");
    EXPECT_EQ(number(-0.0001, 4), "-0.0001");
    EXPECT_EQ(number(-0.0, 2), "0.00");
    EXPECT_EQ(number(12, 0), "12");
    EXPECT_EQ(number(-0.4, 0), "0");
}

TEST(ReportFormat, Tables)
{
    const std::vector<Column> columns{{.title = "Point", .left = true, .min_width = 6}, {.title = "Cap"}, {.title = "Path", .min_width = 6}};
    Table t(columns, false, 10);
    t.row({"u1/Z", "0.1", "1.25"});
    t.row({"a_long_name/Z", "", "12345.67"});
    t.row({"a_long_name_alone"});
    t.blank();
    t.rule();
    t.row({"u2/Z", "", "2"});
    EXPECT_EQ(t.text(), "Point   Cap      Path\n"
                        "---------------------\n"
                        "u1/Z    0.1      1.25\n"
                        "a_long_name/Z\n"
                        "             12345.67\n"
                        "a_long_name_alone\n"
                        "\n"
                        "---------------------\n"
                        "u2/Z                2\n");
    Table wide(columns, true, 10);
    wide.row({"a_long_name/Z", "", "1"});
    wide.row({"u", "2", "3"});
    EXPECT_EQ(wide.text(), "Point          Cap    Path\n"
                           "--------------------------\n"
                           "a_long_name/Z            1\n"
                           "u                2       3\n");
}

TEST(ReportFormat, VersionIsTheManifests)
{
    EXPECT_NE(read(std::filesystem::path(STA_SOURCE_DIR) / "le_extension.toml").find(std::format("\nversion = \"{}\"\n", sta::report::version)), std::string::npos);
}

TEST(ReportTiming, MatchesGoldenReports)
{
    for (const Golden &g : goldens)
        EXPECT_EQ(make(g), read(golden_file(g))) << g.name;
}

TEST(ReportTiming, DISABLED_WriteGoldenReports)
{
    std::filesystem::create_directories(data_dir / "reports");
    for (const Golden &g : goldens)
        std::ofstream(golden_file(g)) << make(g);
}

// Each line's Path is the one before it plus its Incr, from the clock's edge
// to the arrival and to the required time, whatever is shown.
TEST(ReportTiming, IncrementsAddUp)
{
    struct Case
    {
        const char *design, *text;
        void (*constrain)(Reports &);
    };
    const char *as_data = R"(
module asdata (clk, c2, d, q);
  input clk, c2, d;
  output q;
  wire n;
  XOR2_X1 x (.A(d), .B(clk), .Z(n));
  DFF_X1 r (.D(n), .CK(c2), .Q(q));
endmodule
)";
    const Case cases[] = {
        {"reg2reg", "", constrain_reg2reg},
        {"reg2reg", "", constrain_wires},
        {"multiclock", "", constrain_multiclock},
        // Ideal clocks, a driven clock port, input delays from pins.
        {"multiclock", "",
         [](Reports &f)
         {
             constrain_multiclock(f);
             STA_DELETE(f, propagated_clock, propagated_clocks, all_objects);
             f.sdc({"set_clock_latency 0.3 [all_clocks]", "set_drive 1 [get_ports clk_a]",
                    "set_input_delay 0.1 -clock div2 [get_ports d]"});
         }},
        {"multiclock", "",
         [](Reports &f)
         {
             constrain_multiclock(f);
             f.sdc({"set_drive 1 [get_ports clk_a]", "set_input_transition 0.1 [get_ports clk_b]", "set_clock_latency -source -late 0.4 div2",
                    "set_input_delay 0.1 -clock clk_a -reference_pin [get_pins ra/CK] [get_ports d]"});
         }},
        // Through the registers' resets.
        {"reg2reg", "",
         [](Reports &f)
         {
             constrain_wires(f);
             f.option("timing_enable_preset_clear_arcs", "true");
         }},
        // Delays and multicycles between launch edges that aren't at 0.
        {"multiclock", "",
         [](Reports &f)
         {
             constrain_multiclock(f);
             f.sdc({"set_max_delay 0.7 -from [get_clocks clk_a]", "set_min_delay 0.1 -to [get_ports out]",
                    "set_max_delay 0.6 -ignore_clock_latency -from [get_cells ra]", "set_multicycle_path 2 -from [get_clocks div2]"});
         }},
        // Delays without a clock at either end.
        {"reg2reg", "",
         [](Reports &f)
         {
             f.sdc({"set_max_delay 1 -to [get_ports out]", "set_max_delay 0.8 -to [get_pins r1/D]", "set_min_delay 0.1 -to [get_pins r1/D]",
                    "set_output_delay 0.1 [get_ports out]"});
         }},
        // Clocks that are data from their ports on, one edge or the other.
        {"asdata", as_data,
         [](Reports &f)
         {
             f.sdc({"create_clock -name clk -period 1 -waveform {0.2 0.6} [get_ports clk]", "create_clock -name c2 -period 1 [get_ports c2]",
                    "set_clock_latency -source 0.07 clk", "set_drive 1 [get_ports clk]", "set_propagated_clock clk"});
         }},
    };
    std::size_t lines = 0;
    // Each without derates, then with.
    for (std::size_t i = 0; i < 2 * std::size(cases); ++i)
    {
        const Case &c = cases[i / 2];
        Reports f(c.design, c.text);
        c.constrain(f);
        if (i % 2)
            f.sdc({"set_timing_derate -early 0.93", "set_timing_derate -late 1.07", "set_timing_derate -late -clock 1.13", "set_timing_derate -late -cell_check 1.21",
                   "set_timing_derate -early -net_delay 0.71"});
        SCOPED_TRACE(c.design);
        for (const char *type : {"full", "full_clock", "full_clock_expanded", "short"})
            for (const bool pins : {false, true})
            {
                std::vector<std::string> args{"-path_type", type, "-delay_type", "min_max", "-max_paths", "40", "-nworst", "4", "-significant_digits", "9", "-per_group"};
                if (pins)
                    args.insert(args.end(), {"-input_pins", "-nets"});
                std::istringstream text(f.report(args));
                // Name, then Incr, a marker, Path and a transition.
                const std::regex both(R"(^.*?\s(-?\d+\.\d{9})(?: &)?\s+(-?\d+\.\d{9})(?: [rf])?$)"), alone(R"(^data (?:arrival|required) time\s+(-?\d+\.\d{9})$)");
                std::string line;
                double at = 0;
                bool open = false, arriving = false;
                const std::size_t before = lines;
                std::smatch m;
                while (std::getline(text, line))
                {
                    if (line.starts_with("Point "))
                    {
                        at = 0;
                        open = arriving = true;
                    }
                    if (line.starts_with("clock ") && line.contains(" edge)"))
                        at = 0;
                    if (!open)
                        continue;
                    if (std::regex_match(line, m, both))
                    {
                        at += std::stod(m[1]);
                        EXPECT_NEAR(at, std::stod(m[2]), 2e-8) << type << ": " << line;
                        ++lines;
                    }
                    else if (std::regex_match(line, m, alone))
                    {
                        EXPECT_NEAR(at, std::stod(m[1]), 2e-8) << type << ": " << line;
                        // The required time comes next, then the sums.
                        at = 0;
                        open = arriving;
                        arriving = false;
                    }
                }
                EXPECT_FALSE(open);
                EXPECT_GT(lines, before);
            }
    }
    EXPECT_GT(lines, 1000u);
}

TEST(ReportTiming, SlackIsTheEngines)
{
    double before[2] = {};
    for (const auto constrain : {constrain_reg2reg, constrain_wires})
    {
        Reports f("reg2reg");
        constrain(f);
        le::ext::ReadView view = f.session.read();
        const auto slacks = *f.engine->slacks(view, f.scenario);
        for (const int mm : {early, late})
        {
            const auto text = sta::report::report_timing(*f.engine, view, std::vector<std::string>{"-delay_type", mm == late ? "max" : "min", "-significant_digits", "9"}, "");
            ASSERT_TRUE(text);
            std::smatch m;
            ASSERT_TRUE(std::regex_search(*text, m, std::regex(R"(slack \(\w+\)\s+(-?\d+\.\d+))")));
            const double worst = std::stod(m[1]);
            EXPECT_NEAR(worst * ns, slacks->summary(mm).worst, 1e-18);
            // Wire resistance changes it.
            EXPECT_GT(std::abs(worst - before[mm]), 1e-3);
            before[mm] = worst;
        }
    }
}

// The report prints the wire's delay and the load's own transition.
TEST(ReportTiming, WireResistance)
{
    Reports f("reg2reg");
    constrain_wires(f);
    le::ext::ReadView view = f.session.read();
    const auto text = sta::report::report_timing(*f.engine, view, std::vector<std::string>{"-input_pins", "-transition_time", "-significant_digits", "9", "-to", "r3/D"}, "");
    ASSERT_TRUE(text);
    const auto delays = *f.engine->delay_calc(view, f.scenario);
    const auto &graph = delays->graph();
    std::smatch m;
    // Transition, Incr and which way, at the end of n2.
    ASSERT_TRUE(std::regex_search(*text, m, std::regex(R"(\nr3/D \(DFFR_X1\) +(\d+\.\d+) +(\d+\.\d+) & +\d+\.\d+ ([rf])\n)"))) << *text;
    const int rf = m[3] == "r" ? rise : fall;
    const auto from = graph.vertex(graph.netlist().find_pin("g2/Z"), true), to = graph.vertex(graph.netlist().find_pin("r3/D"), false);
    double delay = 0;
    graph.for_each_out(from, [&](sta::graph::EdgeId e) { if (graph.edges()[e].to == to) delay = delays->edge(e).delay[late][rf][rf]; });
    EXPECT_GT(delay, 0);
    EXPECT_NEAR(std::stod(m[2]) * ns, delay, 1e-18);
    EXPECT_NEAR(std::stod(m[1]) * ns, delays->slew(to, late, rf) * 0.8, 1e-18); // 10 to 90 %
    EXPECT_GT(delays->slew(to, late, rf), delays->slew(from, late, rf));
}

// A register's output in -from: its paths through there, shown from the clock pin.
TEST(ReportTiming, FromAnOutput)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    auto paths = [&](std::vector<std::string> args)
    {
        const std::string text = f.report(args);
        return text.substr(text.find("Startpoint"));
    };
    const std::string from_q = paths({"-from", "r1/Q", "-to", "r3/D"});
    EXPECT_NE(from_q.find("\nr1/CK (DFFR_X1) "), std::string::npos) << from_q;
    EXPECT_EQ(from_q, paths({"-from", "r1/CK", "-to", "r3/D"}));
    EXPECT_NE(paths({"-fall_from", "r1/Q", "-to", "r3/D"}).find("r1/Q (DFFR_X1)"), std::string::npos);
    EXPECT_NE(paths({"-fall_from", "r1/Q", "-to", "r3/D"}), paths({"-rise_from", "r1/Q", "-to", "r3/D"}));
    // Not a pin further on, nor another register's.
    EXPECT_NE(f.report({"-from", "g1/Z"}).find("No constrained path matches."), std::string::npos);
    EXPECT_NE(f.report({"-from", "r3/Q", "-to", "r3/D"}).find("No constrained path matches."), std::string::npos);
    Reports g("latchy");
    g.sdc({"create_clock -name clk -period 4 [get_ports clk]"});
    EXPECT_NE(g.report({"-from", "la/Q"}).find("Endpoint:   lb "), std::string::npos);
}

TEST(ReportTiming, Violations)
{
    Reports f("reg2reg");
    f.sdc({"create_clock -name clk -period 0.1 [get_ports clk]"});
    EXPECT_NE(f.report({}).find("slack (VIOLATED) "), std::string::npos);
    EXPECT_NE(f.report({"-significant_digits", "0"}).find("slack (VIOLATED: increase significant digits)"), std::string::npos);
    EXPECT_NE(f.report({"-delay_type", "min"}).find("slack (MET) "), std::string::npos);
}

TEST(ReportTiming, UnitsAndDigits)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    const std::string ns_text = f.report({"-to", "out", "-capacitance", "-significant_digits", "6"});
    EXPECT_NE(ns_text.find("time ns, capacitance pF"), std::string::npos);
    std::smatch m;
    const std::regex slack(R"(slack \(\w+\)\s+(-?\d+\.(\d+)))"), load(R"(r3/Q \(DFFR_X1\)\s+1\s+(\d+\.\d+))");
    ASSERT_TRUE(std::regex_search(ns_text, m, slack));
    const double in_ns = std::stod(m[1]);
    ASSERT_TRUE(std::regex_search(ns_text, m, load));
    const double in_pf = std::stod(m[1]);
    // The session's units, then the mode's own, which win.
    {
        le::ext::WriteView view = f.session.write("units");
        le::UserUnits units = view.user_units();
        units.time = 1e-6;
        ASSERT_TRUE(view.set_user_units(units));
    }
    const std::string us_text = f.report({"-to", "out", "-significant_digits", "9"});
    EXPECT_NE(us_text.find("time us, capacitance pF"), std::string::npos);
    ASSERT_TRUE(std::regex_search(us_text, m, slack));
    EXPECT_NEAR(std::stod(m[1]), in_ns / 1000, 2e-9);
    f.sdc({"set_units -time ps -capacitance fF"});
    const std::string ps_text = f.report({"-to", "out", "-capacitance"});
    EXPECT_NE(ps_text.find("time ps, capacitance fF"), std::string::npos);
    ASSERT_TRUE(std::regex_search(ps_text, m, slack));
    EXPECT_NEAR(std::stod(m[1]), in_ns * 1000, 1e-3);
    ASSERT_TRUE(std::regex_search(ps_text, m, load));
    EXPECT_NEAR(std::stod(m[1]), in_pf * 1000, 1e-3);
    // Slack limits are in them too.
    const double ps = in_ns * 1000;
    EXPECT_EQ(count(f.report({"-to", "out", "-slack_lesser_than", std::format("{}", ps + 1)}), "slack ("), 1u);
    EXPECT_EQ(count(f.report({"-to", "out", "-slack_lesser_than", std::format("{}", ps - 1)}), "slack ("), 0u);
    f.option("report_significant_digits", "5");
    const std::string five = f.report({});
    ASSERT_TRUE(std::regex_search(five, m, slack));
    EXPECT_EQ(m[2].length(), 5);
    // Transitions are between the option's thresholds: 10 to 90 % of 0.05.
    const std::regex trans(R"(b \(in\)\s+(\d+\.\d+))");
    f.sdc({"set_units -time ns"});
    std::string text = f.report({"-from", "b", "-transition_time", "-significant_digits", "6"});
    // (set_units back to ns: the session's units again.)
    ASSERT_TRUE(std::regex_search(text, m, trans)) << text;
    EXPECT_NEAR(std::stod(m[1]), 0.00005, 1e-6);
}

TEST(ReportTiming, Filters)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    auto paths = [&](std::vector<std::string> args)
    {
        args.insert(args.end(), {"-path_type", "summary", "-per_group", "-max_paths", "100", "-nworst", "100"});
        const std::string text = f.report(args);
        std::size_t n = 0;
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);)
            n += std::regex_search(line, std::regex(R"( [rf]\s+\S.* [rf]\s+-?\d+\.\d+$)"));
        return n;
    };
    const std::size_t all = paths({});
    EXPECT_GT(all, 10u);
    // Names and tokens alike, and lists in lists.
    EXPECT_EQ(paths({"-from", "r1/CK"}), paths({"-from", "pin:r1/CK"}));
    EXPECT_EQ(paths({"-from", "r1"}), paths({"-from", "instance:r1"}));
    EXPECT_EQ(paths({"-from", "r1"}), paths({"-from", "r1/CK"}));
    EXPECT_EQ(paths({"-from", "port:a"}), paths({"-from", "a"}));
    EXPECT_EQ(paths({"-from", "a b"}), paths({"-from", "{port:a} {{port:b}}"}));
    EXPECT_EQ(paths({"-from", "a b"}), paths({"-from", "a"}) + paths({"-from", "b"}));
    EXPECT_EQ(paths({"-from", "clk"}), all); // the clock, not its port
    EXPECT_EQ(paths({"-from", "sta_clock:default/clk"}), all);
    EXPECT_EQ(paths({"-rise_from", "clk"}), all);
    EXPECT_EQ(paths({"-fall_from", "clk"}), 0u);
    EXPECT_EQ(paths({"-rise_to", "r3/D"}) + paths({"-fall_to", "r3/D"}), paths({"-to", "r3/D"}));
    EXPECT_EQ(paths({"-through", "n1"}), paths({"-through", "net:n1"}));
    EXPECT_EQ(paths({"-through", "n1"}), paths({"-through", "g1/Z"}));
    EXPECT_EQ(paths({"-rise_through", "g1/Z"}) + paths({"-fall_through", "g1/Z"}), paths({"-through", "g1/Z"}));
    EXPECT_GT(paths({"-through", "g1/Z", "-through", "g2/Z"}), 0u);
    EXPECT_EQ(paths({"-through", "g2/Z", "-through", "g1/Z"}), 0u);
    EXPECT_EQ(paths({"-group", "clk"}) + paths({"-group", "**async_default**"}), all);
    EXPECT_LT(paths({"-unique_pins"}), all);
    // An abbreviated option, and one path, or one per group, unless asked.
    EXPECT_EQ(count(f.report({}), "slack ("), 1u);
    EXPECT_EQ(count(f.report({"-per_group"}), "slack ("), 2u);
    EXPECT_EQ(count(f.report({"-max", "3"}), "slack ("), 3u);
    EXPECT_EQ(count(f.report({"-max", "3", "-per_group"}), "slack ("), 5u); // the asynchronous group has two endpoints
    EXPECT_EQ(count(f.report({"-nworst", "2"}), "Startpoint:"), 2u);
    EXPECT_EQ(count(f.report({"-nworst", "2", "-per_group"}), "Startpoint:"), 4u);
    EXPECT_NE(f.report({"-from", "r3/CK", "-to", "r1/D"}).find("No constrained path matches."), std::string::npos);
}

TEST(ReportTiming, Refuses)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    EXPECT_TRUE(f.refused({"-crosstalk_delta"}).starts_with("STA-RPT-002"));
    EXPECT_TRUE(f.refused({"-variation"}).starts_with("STA-RPT-002"));
    EXPECT_TRUE(f.refused({"-pba_mode", "path"}).starts_with("STA-RPT-002"));
    EXPECT_TRUE(f.refused({"-paths", "x"}).starts_with("STA-RPT-002"));
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{{"-path_type", "long"},
                                                                                     {"-delay_type", "typ"},
                                                                                     {"-max_paths", "0"},
                                                                                     {"-nworst", "-1"},
                                                                                     {"-significant_digits", "16"},
                                                                                     {"-scenarios", ""},
                                                                                     {"-group", ""}})
        EXPECT_TRUE(f.refused(args).starts_with("STA-RPT-001")) << args[0];
    EXPECT_TRUE(f.refused({"-group", "nope"}).starts_with("STA-RPT-004"));
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{{"-from", "nope"},
                                                                                     {"-from", ""},
                                                                                     {"-from", "n1"},
                                                                                     {"-from", "net:n1"},
                                                                                     {"-through", "clk_x"},
                                                                                     {"-through", "sta_clock:default/clk"},
                                                                                     {"-to", "pin:nope/A"}})
        EXPECT_TRUE(f.refused(args).starts_with("STA-RPT-003")) << args[0] << " " << args[1] << f.refused(args);
    EXPECT_TRUE(f.refused({"-from", "a", "-rise_from", "b"}).starts_with("STA-SDC-007"));
    EXPECT_TRUE(f.refused({"-fast"}).starts_with("STA-SDC-002"));
    EXPECT_TRUE(f.refused({"extra"}).starts_with("STA-SDC-008"));
    EXPECT_TRUE(f.refused({"-scenarios", "nope"}).starts_with("STA-SCN-005"));
    // An error the slack gives names its scenario.
    f.sdc({"set_timing_derate -late -pocvm_guardband 1.1"});
    EXPECT_TRUE(f.refused({}).starts_with("STA-SRC-019 scenario default: ")) << f.refused({});
}

TEST(ReportTiming, HierarchicalCells)
{
    Reports f("hier");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    const auto &n = *f.netlist;
    ASSERT_GT(n.hier_instances().size(), 1u);
    const std::string block = n.hier_instances()[1].name;
    EXPECT_FALSE(f.report({"-from", block}).empty());
    EXPECT_FALSE(f.report({"-to", "instance:" + block}).empty());
    EXPECT_TRUE(f.refused({"-through", block}).starts_with("STA-RPT-003"));
    ASSERT_FALSE(n.hier_pins().empty());
    const auto &pin = n.hier_pins().front();
    EXPECT_NE(f.refused({"-through", pin.name}).find("hierarchical cell's pin"), std::string::npos);
}

// Several scenarios: the worst of all of them, and each path says whose it is.
TEST(ReportTiming, Scenarios)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    {
        le::ext::WriteView view = f.session.write("second");
        auto data = *view.root().get_sta_scenario(f.scenario);
        data.name = "second";
        data.mode = *sta::model::ensure_mode(view, "fast");
        ASSERT_TRUE(view.create_sta_scenario(data));
        f.mode = data.mode;
    }
    f.sdc({"create_clock -name quick -period 0.5 [get_ports clk]", "create_clock -name clk -period 0.4 -add [get_ports clk]"});
    const std::string all = f.report({"-path_type", "end", "-max_paths", "50", "-nworst", "50", "-per_group"});
    EXPECT_NE(all.find("Scenario : default second"), std::string::npos);
    EXPECT_NE(all.find(" default "), std::string::npos);
    EXPECT_NE(all.find("Path Group: quick"), std::string::npos);
    // The clk groups of both are one, in order.
    EXPECT_EQ(count(all, "Path Group: clk\n"), 1u);
    const std::string group = f.report({"-path_type", "end", "-max_paths", "12", "-nworst", "50", "-group", "clk", "-significant_digits", "6"});
    std::vector<double> slacks;
    std::istringstream lines(group);
    std::smatch m;
    for (std::string line; std::getline(lines, line);)
        if (std::regex_search(line, m, std::regex(R"(\) [rf]\s.*\s(-?\d+\.\d{6})$)")))
            slacks.push_back(std::stod(m[1]));
    EXPECT_EQ(slacks.size(), 12u);
    EXPECT_TRUE(std::ranges::is_sorted(slacks));
    // One path per endpoint over both.
    const std::string worst = f.report({"-max_paths", "50", "-group", "clk", "-to", "r3/D"});
    EXPECT_EQ(count(worst, "Startpoint:"), 1u);
    EXPECT_NE(worst.find("Scenario:   second"), std::string::npos);
    // Only one of them, by name; then its clocks are the only ones.
    const std::string one = f.report({"-scenarios", "sta_scenario:default"});
    EXPECT_EQ(one.find("second"), std::string::npos);
    EXPECT_EQ(count(one, "Scenario:   "), 0u);
    EXPECT_TRUE(f.refused({"-scenarios", "default", "-from", "quick"}).starts_with("STA-RPT-003"));
    EXPECT_TRUE(f.refused({"-scenarios", "default", "-from", "sta_clock:fast/clk"}).starts_with("STA-RPT-003"));
    // A clock's token is of its own mode.
    const std::string fast = f.report({"-from", "sta_clock:fast/clk", "-max_paths", "50", "-nworst", "9", "-path_type", "end"});
    EXPECT_GT(count(fast, " second "), 0u);
    EXPECT_EQ(count(fast, " default "), 1u) << fast; // the header's
    // One list of all groups, each line with its own.
    const std::string sorted = f.report({"-path_type", "summary", "-max_paths", "50", "-nworst", "50"});
    EXPECT_EQ(count(sorted, "Path Type:"), 1u);
    EXPECT_TRUE(std::regex_search(sorted, std::regex("Path Group +Scenario +Slack"))) << sorted;
    EXPECT_NE(sorted.find("quick"), std::string::npos);
}

// -per_scenario: each scenario's own lists, each as if it were reported alone.
TEST(ReportTiming, PerScenario)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    {
        le::ext::WriteView view = f.session.write("second");
        auto data = *view.root().get_sta_scenario(f.scenario);
        data.name = "second";
        data.mode = *sta::model::ensure_mode(view, "fast");
        ASSERT_TRUE(view.create_sta_scenario(data));
        f.mode = data.mode;
    }
    f.sdc({"create_clock -name clk -period 0.4 [get_ports clk]"});
    const auto body = [&](const std::vector<std::string> &args)
    {
        const std::string text = f.report(args);
        return text.substr(text.find("****\n\n") + 6);
    };
    const auto without = [](std::string text, const std::string &what)
    {
        for (std::size_t at; (at = text.find(what)) != std::string::npos;)
            text.erase(at, what.size());
        return text;
    };
    for (const char *type : {"full", "end", "summary"})
        for (const bool per_group : {false, true})
        {
            SCOPED_TRACE(std::format("{} {}", type, per_group));
            std::vector<std::string> args{"-path_type", type, "-max_paths", "3", "-nworst", "2", "-delay_type", "min_max"};
            if (per_group)
                args.push_back("-per_group");
            auto with = [&](std::initializer_list<std::string> more)
            {
                auto all = args;
                all.insert(all.end(), more);
                return body(all);
            };
            const std::string each = with({"-per_scenario"});
            const std::string first = with({"-scenarios", "default"}), second = with({"-scenarios", "second"});
            EXPECT_LT(each.find("Scenario:   default"), each.find("Scenario:   second"));
            EXPECT_EQ(without(without(each, "Scenario:   default\n"), "Scenario:   second\n"), first + second);
            // Alone it changes nothing; together the limits are for both.
            EXPECT_EQ(with({"-scenarios", "default", "-per_scenario"}), first);
            EXPECT_NE(with({}), each);
        }
    // Together is one list over all scenarios and groups, worst first.
    std::istringstream lines(f.report({"-path_type", "summary", "-max_paths", "20", "-nworst", "2", "-significant_digits", "6"}));
    std::vector<double> slacks;
    std::set<std::string> from;
    std::smatch m;
    for (std::string line; std::getline(lines, line);)
        if (std::regex_search(line, m, std::regex(R"( (default|second) +(-?\d+\.\d{6})$)")))
        {
            from.insert(m[1]);
            slacks.push_back(std::stod(m[2]));
        }
    EXPECT_EQ(from.size(), 2u);
    EXPECT_GT(slacks.size(), 10u);
    EXPECT_TRUE(std::ranges::is_sorted(slacks));
    // The limits count in each list: the worst path overall, or of each scenario.
    auto only = [&](std::vector<std::string> args)
    {
        args.insert(args.end(), {"-significant_digits", "6"});
        const std::string text = f.report(args);
        std::vector<double> out;
        const std::regex slack(R"(slack \(\w+\) +(-?\d+\.\d+))");
        for (std::sregex_iterator it(text.begin(), text.end(), slack), end; it != end; ++it)
            out.push_back(std::stod((*it)[1]));
        return out;
    };
    const auto grouped = only({"-max_paths", "1", "-per_group"}), overall = only({"-max_paths", "1"});
    EXPECT_EQ(grouped.size(), 2u); // clk, **async_default**
    ASSERT_EQ(overall.size(), 1u);
    EXPECT_EQ(overall[0], std::ranges::min(grouped));
    EXPECT_EQ(only({"-max_paths", "1", "-per_scenario", "-per_group"}).size(), 3u); // the second has no reset paths
    const auto each = only({"-max_paths", "1", "-per_scenario"});
    ASSERT_EQ(each.size(), 2u);
    EXPECT_EQ(std::ranges::min(each), overall[0]);
    EXPECT_EQ(only({"-max_paths", "1", "-delay_type", "min_max"}).size(), 2u);
    EXPECT_EQ(only({"-max_paths", "7", "-nworst", "7"}).size(), 7u);
    // The N worst of everything, whichever group and scenario they are in.
    const auto most = only({"-max_paths", "400", "-nworst", "400"}), few = only({"-max_paths", "9", "-nworst", "400"});
    ASSERT_GT(most.size(), 20u);
    EXPECT_TRUE(std::ranges::equal(few, std::span(most).first(9)));
    // A scenario with nothing to list says so, first or last.
    for (const char *clock : {"sta_clock:default/clk", "sta_clock:fast/clk"})
    {
        const std::string one = f.report({"-per_scenario", "-from", clock});
        const std::string other = clock == std::string("sta_clock:fast/clk") ? "default" : "second";
        EXPECT_NE(one.find("Scenario:   " + other + "\nNo constrained path matches.\n"), std::string::npos) << one;
        EXPECT_EQ(count(one, "No constrained path matches."), 1u);
    }
}

// A scenario only analysed for setup has no hold paths to report.
TEST(ReportTiming, ScenarioAnalyses)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    EXPECT_EQ(count(f.report({"-delay_type", "min_max", "-per_group"}), "Startpoint:"), 4u);
    {
        le::ext::WriteView view = f.session.write("setup only");
        ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.hold = false}));
    }
    const std::string both = f.report({"-delay_type", "min_max", "-per_group"});
    EXPECT_EQ(count(both, "Startpoint:"), 2u);
    EXPECT_EQ(count(both, "Path Type:  max"), 2u);
    EXPECT_NE(f.report({"-delay_type", "min"}).find("No constrained path matches."), std::string::npos);
}
