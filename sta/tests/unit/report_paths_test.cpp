// The report's tables and sta_paths (STA-070, plan §5.13.1-2): reference
// reports, amounts that add up, units, filters, several scenarios, and what
// is refused.
//
// To write the reference reports again after a change you have looked at:
//   sta_tests --gtest_also_run_disabled_tests --gtest_filter='*WriteReferenceReports'

#include "search_fixture.hpp"

#include "model/analysis.hpp"
#include "report/paths.hpp"
#include "report/table.hpp"
#include "report/version.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;
    using sta::report::Table;

    struct Reports : Clocks
    {
        using Clocks::Clocks;

        sta::Result<std::string> run_report(const std::vector<std::string> &args)
        {
            le::ext::ReadView view = session.read();
            return sta::report::report_paths(*engine, view, args, "2026-01-02 03:04:05");
        }
        std::string report(const std::vector<std::string> &args)
        {
            auto text = run_report(args);
            EXPECT_TRUE(text) << (text ? "" : text.error().text);
            return text ? *text : "";
        }
        // Setup paths and what else is on the setup side.
        std::string setup(std::vector<std::string> args)
        {
            args.insert(args.begin(), {"-check", "setup"});
            return report(args);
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

    // A design with a check of every kind.
    struct EveryCheck : Reports
    {
        static constexpr const char *library = R"(library (checked) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (AFF_X1) { ff (IQ, IQN) { clocked_on : "CK"; next_state : "D"; }
    pin (CK) { direction : input; clock : true; capacitance : 0.0018; min_pulse_width_high : 0.35; min_pulse_width_low : 0.3; min_period : 0.9; }
    pin (D) { direction : input; capacitance : 0.0015;
      timing () { related_pin : "CK"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.05"); } fall_constraint (scalar) { values ("0.06"); } }
      timing () { related_pin : "CK"; timing_type : hold_rising; rise_constraint (scalar) { values ("0.01"); } fall_constraint (scalar) { values ("0.02"); } } }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CK"; timing_type : rising_edge; timing_sense : non_unate; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.12"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } } }
  cell (TWO_X1) {
    pin (C1) { direction : input; clock : true; capacitance : 0.002; }
    pin (C2) { direction : input; clock : true; capacitance : 0.002;
      timing () { related_pin : "C1"; timing_type : skew_rising; rise_constraint (scalar) { values ("0.08"); } } } }
  cell (STILL_X1) {
    pin (CK) { direction : input; clock : true; capacitance : 0.002; }
    pin (H) { direction : input; capacitance : 0.002;
      timing () { related_pin : "CK"; timing_type : nochange_high_high; rise_constraint (scalar) { values ("0.03"); } fall_constraint (scalar) { values ("0.05"); } } } }
}
)";
        static constexpr const char *text = R"(
module AFF_X1 (CK, D, Q);
  input CK, D;
  output Q;
endmodule
module TWO_X1 (C1, C2);
  input C1, C2;
endmodule
module STILL_X1 (CK, H);
  input CK, H;
endmodule
module every_check (clk, rst_n, d, hold_still, out);
  input clk, rst_n, d, hold_still;
  output out;
  wire k, k1, k2, gk, a, b, n;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(k1));
  CKBUF_X1 c2 (.A(k1), .Z(k2));
  DFFR_X1 r1 (.D(d), .CK(k), .RN(rst_n), .Q(a));
  AFF_X1 r2 (.D(a), .CK(k), .Q(b));
  NAND2_X1 gate (.A(k), .B(a), .Z(gk));
  NAND2_X1 g (.A(a), .B(b), .Z(n));
  DFF_X1 r3 (.D(n), .CK(gk), .Q(out));
  TWO_X1 two (.C1(k), .C2(k2));
  STILL_X1 still (.CK(k), .H(hold_still));
endmodule
)";
        EveryCheck() : Reports("every_check", text, {library})
        {
            sdc({"create_clock -name clk -period 0.8 -waveform {0 0.36} [get_ports clk]", "set_propagated_clock clk", "set_clock_latency -source -late 0.05 clk",
                 "set_clock_latency -source -early 0.03 clk", "set_timing_derate -late 1.05", "set_timing_derate -early 0.95", "set_clock_jitter -clock clk -cycle 0.01 -duty_cycle 0.02",
                 "set_input_delay 0.1 -clock clk [get_ports {d rst_n hold_still}]", "set_output_delay 0.1 -clock clk [get_ports out]", "set_input_transition 0.05 [all_inputs]",
                 "set_data_check 0.02 -from [get_pins g/A] -to [get_pins g/B]"});
        }
    };
    const std::vector<std::string> every_kind{"setup", "recovery", "clock gating setup", "data setup", "no-change setup", "hold", "removal", "clock gating hold", "data hold", "no-change hold",
                                              "high pulse width", "low pulse width", "minimum period", "largest skew"};

    struct Reference
    {
        const char *name;
        const char *design; // reg2reg, multiclock or every_check
        std::vector<std::string> args;
        bool wires = false;
        std::vector<const char *> sdc;
    };
    const std::vector<Reference> references{
        {"setup", "reg2reg", {"-check", "setup"}},
        {"clocks", "reg2reg", {"-with_clocks", "-split_by", "group", "-check", "both"}},
        {"master_clocks", "multiclock", {"-with_master_clocks", "-split_by", "group", "-from", "sta_clock:default/div2", "-check", "both"}},
        {"ideal_master_clocks", "multiclock", {"-check", "setup", "-with_master_clocks", "-from", "rm", "-to", "rb"}, false, {"set_clock_latency 0.3 [all_clocks]"}},
        {"ideal_clocks", "reg2reg", {"-check", "setup", "-with_clocks", "-to", "r3/D"}, false, {"set_clock_latency 0.3 clk"}},
        {"list", "reg2reg", {"-list", "-count", "10", "-check", "both", "-split_by", "group"}},
        {"list_all", "multiclock", {"-check", "setup", "-list", "-count", "4", "-per_endpoint", "2"}},
        {"split_nets", "reg2reg", {"-check", "setup", "-split_nets", "-to", "r3/D"}},
        {"slew", "reg2reg", {"-check", "setup", "-columns", "slew", "-to", "r3/D"}},
        {"load", "reg2reg", {"-check", "setup", "-columns", "load", "-to", "r3/D"}},
        {"derates", "reg2reg", {"-columns", "derate", "-with_clocks", "-to", "r3/D", "-check", "both"}, false, {"set_timing_derate -late -cell_delay -cell_check 1.1", "set_timing_derate -late -net_delay 1.05"}},
        {"every_column", "reg2reg", {"-check", "setup", "-with_clocks", "-columns", "slew load derate", "-digits", "5", "-split_by", "group"}, true},
        {"async", "reg2reg", {"-in_group", "auto_async", "-check", "both", "-from", "rst_n"}},
        {"output", "reg2reg", {"-to", "out", "-check", "both"}},
        {"input", "reg2reg", {"-from", "a", "-with_clocks", "-check", "both"}},
        {"wires", "reg2reg", {"-check", "setup", "-with_clocks", "-columns", "slew load"}, true},
        {"multicycle", "reg2reg", {"-to", "r3/D", "-check", "both"}, false, {"set_multicycle_path 2 -to [get_pins r3/D]"}},
        {"max_delay", "multiclock", {"-check", "setup", "-with_clocks", "-to", "out"}, false, {"set_max_delay 0.7 -to [get_ports out]"}},
        {"max_delay_no_latency", "multiclock", {"-check", "setup", "-with_clocks", "-to", "out"}, false, {"set_max_delay 0.7 -ignore_clock_latency -to [get_ports out]"}},
        {"path_group", "reg2reg", {"-check", "setup", "-in_group", "mine", "-with_clocks"}, false, {"group_path -name mine -to [get_pins r3/D]"}},
        {"every_check", "every_check", {"-with_clocks"}},
        {"every_check_list", "every_check", {"-list", "-count", "3"}},
    };
    std::filesystem::path reference_file(const Reference &g) { return data_dir / "paths" / (std::string(g.name) + ".rpt"); }

    std::string make(const Reference &g)
    {
        const std::string design = g.design;
        if (design == "every_check")
            return EveryCheck().report(g.args);
        Reports f(design);
        design == "multiclock" ? constrain_multiclock(f) : g.wires ? constrain_wires(f) : constrain_reg2reg(f);
        if (std::string(g.name).starts_with("ideal"))
            STA_DELETE(f, propagated_clock, propagated_clocks, all_objects);
        for (const char *command : g.sdc)
            f.sdc({command});
        return f.report(g.args);
    }

    // A path as printed.
    struct Printed
    {
        struct Row
        {
            std::map<std::string, std::string> cells; // by column title
            double at(const std::string &title) const
            {
                const auto c = cells.find(title);
                return c == cells.end() || c->second.empty() ? 0 : std::stod(c->second);
            }
        };
        std::map<std::string, std::string> fields;
        std::map<std::string, std::vector<Row>> tables;
        std::vector<std::pair<double, std::string>> slack;

        double slack_field() const { return std::stod(fields.at("Slack")); }
    };

    std::string trim(std::string text)
    {
        text.erase(0, std::min(text.find_first_not_of(' '), text.size()));
        text.erase(text.find_last_not_of(' ') + 1);
        return text;
    }

    std::vector<Printed> parse(const std::string &report)
    {
        std::vector<std::string> lines;
        std::istringstream in(report);
        for (std::string line; std::getline(in, line);)
            lines.push_back(line);
        const auto rule = [&](std::size_t i) { return i < lines.size() && !lines[i].empty() && lines[i].find_first_not_of('=') == std::string::npos; };
        std::vector<Printed> out;
        for (std::size_t i = 0; i < lines.size(); ++i)
        {
            if (!rule(i + 1) || rule(i) || lines[i].empty())
                continue;
            const std::string title = lines[i];
            i += 2;
            if (title == "Summary")
                for (i += 2; !rule(i); ++i)
                    ;
            else if (title.starts_with("Path "))
            {
                EXPECT_EQ(title, std::format("Path {}", out.size()));
                out.emplace_back();
                for (; !rule(i); ++i)
                    out.back().fields[lines[i].substr(0, lines[i].find(':'))] = trim(lines[i].substr(10));
            }
            else if (title == "Slack")
                for (; !rule(i); ++i)
                {
                    std::size_t end = 0;
                    const double amount = std::stod(lines[i], &end);
                    out.back().slack.emplace_back(amount, trim(lines[i].substr(end)));
                }
            else
            {
                std::vector<std::pair<std::size_t, std::string>> columns;
                std::istringstream titles(lines[i]);
                for (std::string word; titles >> word;)
                    columns.emplace_back(lines[i].find(word), word);
                std::vector<Printed::Row> &rows = out.back().tables[title];
                for (i += 2; !rule(i); ++i)
                {
                    EXPECT_FALSE(lines[i].ends_with(' ')) << lines[i];
                    Printed::Row row;
                    for (std::size_t c = 0; c < columns.size(); ++c)
                        if (columns[c].first < lines[i].size())
                            row.cells[columns[c].second] =
                                trim(lines[i].substr(columns[c].first, c + 1 < columns.size() ? columns[c + 1].first - columns[c].first : std::string::npos));
                    rows.push_back(std::move(row));
                }
            }
        }
        return out;
    }

    // The slacks of a -list report, in order.
    std::vector<double> listed(const std::string &report)
    {
        std::vector<double> out;
        std::istringstream lines(report);
        std::smatch m;
        for (std::string line; std::getline(lines, line);)
            if (std::regex_search(line, m, std::regex(R"(^ *(\d+) +(-?\d+\.\d+)  )")))
            {
                EXPECT_EQ(std::stoul(m[1]), out.size()) << line;
                out.push_back(std::stod(m[2]));
            }
        return out;
    }
}

TEST(ReportTable, Numbers)
{
    using sta::report::number;
    EXPECT_EQ(number(1.23456, 3), "1.235");
    EXPECT_EQ(number(-0.0001, 3), "0.000");
    EXPECT_EQ(number(-0.0001, 4), "-0.0001");
    EXPECT_EQ(number(-0.0, 2), "0.00");
    EXPECT_EQ(number(12, 0), "12");
    EXPECT_EQ(number(-0.4, 0), "0");
}

TEST(ReportTable, SectionsShareTheirWidths)
{
    Table t({{.title = "Cell", .number = true, .min_width = 6}, {.title = "Total", .number = true, .min_width = 6}, {.title = "Kind"}, {.title = "Pin"}});
    t.section("First");
    t.row({"0.1", "1.25", "INV", "a/very/long/name/A -> Z"});
    t.row({"", "-12345.67", "", "u1"});
    t.row({"2"});
    t.section("Second");
    t.row({"-0.1", "1", "NAND2_X1", "u2"});
    EXPECT_EQ(t.text(), "First\n"
                        "================================\n"
                        "Cell    Total      Kind      Pin\n"
                        "================================\n"
                        " 0.1         1.25  INV       a/very/long/name/A -> Z\n"
                        "        -12345.67            u1\n"
                        "   2\n"
                        "================================\n"
                        "\n"
                        "Second\n"
                        "================================\n"
                        "Cell    Total      Kind      Pin\n"
                        "================================\n"
                        "-0.1            1  NAND2_X1  u2\n"
                        "================================\n"
                        "\n");
}

TEST(ReportTable, VersionIsTheManifests)
{
    EXPECT_NE(read(std::filesystem::path(STA_SOURCE_DIR) / "le_extension.toml").find(std::format("\nversion = \"{}\"\n", sta::report::version)), std::string::npos);
}

TEST(ReportPaths, MatchesReferenceReports)
{
    for (const Reference &g : references)
        EXPECT_EQ(make(g), read(reference_file(g))) << g.name;
}

TEST(ReportPaths, DISABLED_WriteReferenceReports)
{
    std::filesystem::create_directories(data_dir / "paths");
    for (const Reference &g : references)
        std::ofstream(reference_file(g)) << make(g);
}

// In every table each Total is the one before plus the row's delays, the slack's
// lines add up to it, and they and the tables give the same amounts.
TEST(ReportPaths, AmountsAddUp)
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
    std::size_t rows = 0, clocks = 0, shared = 0;
    // Each without derates, then with.
    for (std::size_t i = 0; i < 2 * std::size(cases); ++i)
    {
        const Case &c = cases[i / 2];
        Reports f(c.design, c.text);
        c.constrain(f);
        if (i % 2)
            f.sdc({"set_timing_derate -early 0.93", "set_timing_derate -late 1.07", "set_timing_derate -late -clock 1.13", "set_timing_derate -late -cell_check 1.21",
                   "set_timing_derate -early -net_delay 0.71"});
        SCOPED_TRACE(std::format("{} {}", c.design, i));
        std::vector<std::vector<Printed>> all;
        for (const std::vector<std::string> &with : std::vector<std::vector<std::string>>{
                 {}, {"-with_clocks"}, {"-with_master_clocks"}, {"-with_clocks", "-split_nets"}, {"-with_master_clocks", "-columns", "slew load derate"}})
        {
            std::vector<std::string> args{"-check", "both", "-count", "40", "-per_endpoint", "4", "-digits", "9", "-split_by", "group"};
            args.insert(args.end(), with.begin(), with.end());
            all.push_back(parse(f.report(args)));
            ASSERT_FALSE(all.back().empty());
            for (const Printed &p : all.back())
            {
                const auto line = [&](const std::string &name) -> const std::pair<double, std::string> *
                {
                    const auto at = std::ranges::find_if(p.slack, [&](const auto &l) { return l.second.starts_with(name); });
                    return at == p.slack.end() ? nullptr : &*at;
                };
                const std::string where = p.fields.at("Start") + " to " + p.fields.at("End") + " " + p.fields.at("Check");
                ASSERT_FALSE(p.slack.empty()) << where;
                double sum = 0;
                for (const auto &[amount, name] : p.slack)
                    sum += name == "slack" ? 0 : amount;
                EXPECT_EQ(p.slack.back().second, "slack");
                EXPECT_NEAR(sum, p.slack.back().first, 1e-8) << where;
                EXPECT_EQ(p.slack.back().first, p.slack_field()) << where;
                for (const auto &[title, table] : p.tables)
                {
                    ASSERT_FALSE(table.empty()) << where;
                    const bool data = title == "Data path";
                    double total = data ? 0 : table.front().at("Total");
                    for (std::size_t r = data ? 0 : 1; r < table.size(); ++r)
                    {
                        total += table[r].at("Cell") + table[r].at("Wire");
                        const std::string properties = table[r].cells.at("Properties");
                        if (const std::size_t at = properties.find("ideal latency "); at != std::string::npos)
                            total += std::stod(properties.substr(at + 14));
                        EXPECT_NEAR(table[r].at("Total"), total, 5e-9 * static_cast<double>(r + 1)) << title << " of " << where;
                        shared += properties.ends_with(", shared");
                        ++rows;
                    }
                }
                ASSERT_TRUE(line("data path")) << where;
                EXPECT_NEAR(std::abs(line("data path")->first), std::abs(p.tables.at("Data path").back().at("Total")), 2e-9) << where;
                std::smatch m;
                if (const auto *skew = line("clock skew"); skew && std::regex_match(skew->second, m, std::regex(R"(clock skew: (\S+) at end, (\S+) at start)")))
                {
                    if (p.tables.contains("Start clock path"))
                        EXPECT_EQ(p.tables.at("Start clock path").back().at("Total"), std::stod(m[2])) << where;
                    if (p.tables.contains("End clock path"))
                        EXPECT_EQ(p.tables.at("End clock path").back().at("Total"), std::stod(m[1])) << where;
                    EXPECT_NEAR(std::abs(skew->first), std::abs(std::stod(m[1]) - std::stod(m[2])), 2e-9) << where;
                }
                clocks += p.tables.size() - 1;
            }
        }
        // More tables, rows and columns change no amount.
        for (const auto &other : all)
        {
            ASSERT_EQ(other.size(), all[0].size());
            for (std::size_t k = 0; k < other.size(); ++k)
            {
                EXPECT_EQ(other[k].fields, all[0][k].fields);
                ASSERT_EQ(other[k].slack.size(), all[0][k].slack.size());
                for (std::size_t l = 0; l < other[k].slack.size(); ++l)
                    EXPECT_EQ(other[k].slack[l].first, all[0][k].slack[l].first);
            }
        }
    }
    EXPECT_GT(rows, 1000u);
    EXPECT_GT(clocks, 100u);
    EXPECT_GT(shared, 10u);
}

TEST(ReportPaths, SlackIsTheEngines)
{
    double before[2] = {};
    for (const auto constrain : {constrain_reg2reg, constrain_wires})
    {
        Reports f("reg2reg");
        constrain(f);
        const auto slacks = [&]
        {
            le::ext::ReadView view = f.session.read();
            return *f.engine->slacks(view, f.scenario);
        }();
        for (const int mm : {early, late})
        {
            const auto paths = parse(f.report({"-check", mm == late ? "setup" : "hold", "-digits", "9"}));
            ASSERT_EQ(paths.size(), 2u); // and the resets
            const double worst = std::min(paths[0].slack_field(), paths[1].slack_field());
            EXPECT_NEAR(worst * ns, slacks->summary(mm).worst, 1e-18);
            // Wire resistance changes it.
            EXPECT_GT(std::abs(worst - before[mm]), 1e-3);
            before[mm] = worst;
        }
    }
}

// The wire's delay and the load's own transition, on its cell's row and on a row
// of its own.
TEST(ReportPaths, WireResistance)
{
    Reports f("reg2reg");
    constrain_wires(f);
    const auto together = parse(f.setup({"-columns", "slew", "-digits", "9", "-to", "r3/D"}));
    const auto apart = parse(f.setup({"-columns", "slew", "-split_nets", "-digits", "9", "-to", "r3/D"}));
    ASSERT_EQ(together.size(), 1u);
    ASSERT_EQ(apart.size(), 1u);
    const Printed::Row &end = together[0].tables.at("Data path").back();
    ASSERT_EQ(end.cells.at("Pin"), "r3/D");
    const auto &rows = apart[0].tables.at("Data path");
    ASSERT_GT(rows.size(), 2u);
    const Printed::Row &net = rows[rows.size() - 2];
    EXPECT_EQ(net.cells.at("Pin/Net"), "n2");
    EXPECT_TRUE(net.cells.at("Properties").ends_with(", RC")) << net.cells.at("Properties");
    EXPECT_EQ(net.at("Wire"), end.at("Wire"));
    EXPECT_EQ(rows.back().cells.at("Wire"), "");

    le::ext::ReadView view = f.session.read();
    const auto delays = *f.engine->delay_calc(view, f.scenario);
    const auto &graph = delays->graph();
    const int rf = end.cells.at("Properties") == "rise" ? rise : fall;
    const auto from = graph.vertex(graph.netlist().find_pin("g2/Z"), true), to = graph.vertex(graph.netlist().find_pin("r3/D"), false);
    double delay = 0;
    graph.for_each_out(from, [&](sta::graph::EdgeId e) { if (graph.edges()[e].to == to) delay = delays->edge(e).delay[late][rf][rf]; });
    EXPECT_GT(delay, 0);
    EXPECT_NEAR(end.at("Wire") * ns, delay, 1e-18);
    EXPECT_NEAR(end.at("Slew") * ns, delays->slew(to, late, rf) * 0.8, 1e-18); // 10 to 90 %
    EXPECT_EQ(net.at("Slew"), end.at("Slew"));
    EXPECT_GT(delays->slew(to, late, rf), delays->slew(from, late, rf));
}

// How many pins each row's last pin drives, whatever the columns; with the nets on
// rows of their own it is there instead.
TEST(ReportPaths, Fanout)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    using Fanouts = std::vector<std::pair<std::string, std::string>>; // of the rows with one, by pin
    const auto fanouts = [&](std::vector<std::string> args, const char *table)
    {
        args.insert(args.end(), {"-with_clocks", "-from", "r1/CK", "-through", "g1/A", "-to", "r3/D"});
        const auto paths = parse(f.setup(args));
        EXPECT_EQ(paths.size(), 1u);
        Fanouts out;
        for (const Printed::Row &row : paths.at(0).tables.at(table))
        {
            EXPECT_EQ(row.cells.at("Properties").find("fanout"), std::string::npos);
            if (const std::string &fanout = row.cells.at("Fanout"); !fanout.empty())
                out.emplace_back(row.cells.contains("Pin") ? row.cells.at("Pin") : row.cells.at("Pin/Net"), fanout);
        }
        return out;
    };
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{
             {}, {"-columns", "slew load crosstalk"}, {"-digits", "0"}})
    {
        EXPECT_EQ(fanouts(args, "Data path"), (Fanouts{{"r1/CK -> Q", "2"}, {"g1/A -> Z", "1"}, {"g2/A1 -> Z", "1"}}));
        EXPECT_EQ(fanouts(args, "Start clock path"), (Fanouts{{"clk", "1"}, {"ckb/A -> Z", "3"}}));
    }
    // -columns derate splits the nets too.
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{{"-split_nets"}, {"-columns", "slew load derate crosstalk"}})
    {
        EXPECT_EQ(fanouts(args, "Data path"), (Fanouts{{"q1", "2"}, {"n1", "1"}, {"n2", "1"}}));
        EXPECT_EQ(fanouts(args, "Start clock path"), (Fanouts{{"clk", "1"}, {"ck1", "3"}}));
        // The net's row, not that of the port of the same name.
        const auto rows = parse(f.setup([&] { auto a = args; a.insert(a.end(), {"-with_clocks", "-to", "r3/D"}); return a; }())).at(0).tables.at("End clock path");
        EXPECT_EQ(rows.at(0).cells.at("Fanout"), "");
        EXPECT_EQ(rows.at(1).cells.at("Fanout"), "1");
    }
    // An ideal clock's net has no row: its source's has the fanout either way.
    STA_DELETE(f, propagated_clock, propagated_clocks, all_objects);
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{{}, {"-split_nets"}})
        EXPECT_EQ(fanouts(args, "End clock path"), (Fanouts{{"clk", "1"}}));
}

// An output port counts as its set_port_fanout_number. With 0 the fanout and the
// driver's load are still shown.
TEST(ReportPaths, FanoutOfPorts)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    const auto driver = [&] { return parse(f.setup({"-to", "out", "-columns", "load"})).at(0).tables.at("Data path").at(0); };
    const std::string load = driver().cells.at("Load");
    EXPECT_EQ(driver().cells.at("Fanout"), "1");
    EXPECT_FALSE(load.empty());
    for (const char *number : {"5", "0"})
    {
        f.sdc({std::format("set_port_fanout_number {} [get_ports out]", number).c_str()});
        EXPECT_EQ(driver().cells.at("Fanout"), number);
        EXPECT_EQ(driver().cells.at("Load"), load);
        const auto split = parse(f.setup({"-to", "out", "-split_nets"})).at(0).tables.at("Data path");
        EXPECT_EQ(split.at(0).cells.at("Fanout"), "");
        EXPECT_EQ(split.at(1).cells.at("Fanout"), number);
    }
}

// A delay is shown with its derate in it, which is on the same row.
TEST(ReportPaths, Derates)
{
    Reports f("reg2reg");
    constrain_wires(f);
    const std::vector<std::string> args{"-columns", "derate", "-digits", "9", "-to", "r3/D", "-from", "r1/CK", "-through", "g2/A1"};
    const auto plain = parse(f.setup(args));
    f.sdc({"set_timing_derate -late -cell_delay 1.2", "set_timing_derate -late -net_delay 1.1", "set_timing_derate -late -cell_check 1.3"});
    const auto derated = parse(f.setup(args));
    ASSERT_EQ(plain.size(), 1u);
    ASSERT_EQ(derated.size(), 1u);
    const auto &a = plain[0].tables.at("Data path"), &b = derated[0].tables.at("Data path");
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        const bool cell = !b[i].cells.at("Cell").empty(), wire = !b[i].cells.at("Wire").empty();
        EXPECT_FALSE(cell && wire);
        if (!cell && !wire)
            continue;
        EXPECT_EQ(a[i].at("Derate"), 1);
        EXPECT_EQ(b[i].at("Derate"), cell ? 1.2 : 1.1);
        EXPECT_NEAR(b[i].at("Cell") + b[i].at("Wire"), (a[i].at("Cell") + a[i].at("Wire")) * b[i].at("Derate"), 2e-9);
    }
    const auto check = std::ranges::find_if(derated[0].slack, [](const auto &l) { return l.second == "setup time of end, derate 1.300000000"; });
    ASSERT_NE(check, derated[0].slack.end());
}

// The cells the two clocks both go through are marked, and only those.
TEST(ReportPaths, SharedCells)
{
    Reports f("shared_root", R"(
module shared_root (clk, d, q);
  input clk, d;
  output q;
  wire a, b, c, n;
  CKBUF_X1 root (.A(clk), .Z(a));
  CKBUF_X1 left (.A(a), .Z(b));
  CKBUF_X1 right (.A(a), .Z(c));
  DFF_X1 r1 (.D(d), .CK(b), .Q(n));
  DFF_X1 r2 (.D(n), .CK(c), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk"});
    for (const char *more : {"-distinct_routes", "-with_master_clocks", "-split_nets"})
    {
        const auto paths = parse(f.setup({"-with_clocks", more, "-to", "r2/D"}));
        ASSERT_EQ(paths.size(), 1u);
        for (const auto &[title, own] : {std::pair{"Start clock path", "left/A -> Z"}, {"End clock path", "right/A -> Z"}})
        {
            std::map<std::string, std::string> cells;
            for (const Printed::Row &row : paths[0].tables.at(title))
                cells[row.cells.contains("Pin") ? row.cells.at("Pin") : row.cells.at("Pin/Net")] = row.cells.at("Properties");
            EXPECT_EQ(cells.at("root/A -> Z"), "rise, shared");
            EXPECT_EQ(cells.at(own), "rise");
        }
    }
}

// An ideal master's latency is counted where it enters the divider: on a row of
// its own, not as a wire's or a port's delay.
TEST(ReportPaths, IdealMasterLatency)
{
    for (const char *source : {"[get_ports clk_a]", "[get_pins div/CK]"})
        for (const char *more : {"-with_master_clocks", "-split_nets"})
        {
            Reports f("multiclock");
            const std::string master = std::string("create_clock -name m -period 1 ") + source;
            const std::string divided = std::string("create_generated_clock -name d -divide_by 2 -master_clock m -source ") + source + " [get_pins div/Q]";
            f.sdc({master.c_str(), "set_clock_latency 0.3 m", "set_clock_latency -source 0.1 m", "create_clock -name clk_b -period 1.5 [get_ports clk_b]",
                   divided.c_str(), "set_propagated_clock d"});
            std::vector<std::string> args{"-from", "sta_clock:default/d", "-through", "rm/Q", "-to", "rb", "-with_master_clocks"};
            if (std::string(more) != args.back())
                args.push_back(more);
            const std::string text = f.setup(args);
            SCOPED_TRACE(text);
            const auto paths = parse(text);
            ASSERT_EQ(paths.size(), 1u);
            const auto &rows = paths[0].tables.at("Start clock path");
            int found = 0;
            for (std::size_t i = 0; i < rows.size(); ++i)
            {
                EXPECT_LT(rows[i].at("Wire"), 0.1);
                EXPECT_EQ(rows[i].cells.at("Properties").find("port drive"), std::string::npos);
                if (!rows[i].cells.at("Properties").ends_with("ideal latency 0.300"))
                    continue;
                ++found;
                ASSERT_GT(i, 0u);
                EXPECT_NEAR(rows[i].at("Total"), rows[i - 1].at("Total") + 0.3, 1e-9);
            }
            EXPECT_EQ(found, 1);
        }
}

// A register's output in -from: its paths through there, shown from the clock pin.
TEST(ReportPaths, FromAnOutput)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    auto paths = [&](std::vector<std::string> args)
    {
        const std::string text = f.setup(args);
        return text.substr(std::min(text.find("Path 0"), text.size()));
    };
    const std::string from_q = paths({"-from", "r1/Q", "-to", "r3/D"});
    EXPECT_NE(from_q.find("\nStart:    r1/CK\n"), std::string::npos) << from_q;
    EXPECT_EQ(from_q, paths({"-from", "r1/CK", "-to", "r3/D"}));
    EXPECT_NE(paths({"-fall_from", "r1/Q", "-to", "r3/D"}).find("r1/CK -> Q"), std::string::npos);
    EXPECT_NE(paths({"-fall_from", "r1/Q", "-to", "r3/D"}), paths({"-rise_from", "r1/Q", "-to", "r3/D"}));
    // Not a pin further on, nor another register's.
    EXPECT_NE(f.setup({"-from", "g1/Z"}).find("No path found."), std::string::npos);
    EXPECT_NE(f.setup({"-from", "r3/Q", "-to", "r3/D"}).find("No path found."), std::string::npos);
    Reports g("latchy");
    g.sdc({"create_clock -name clk -period 4 [get_ports clk]"});
    EXPECT_NE(g.setup({"-from", "la/Q"}).find("End:      lb/"), std::string::npos);
}

// Time borrowed at a latch: said of the path into it, and in the amounts of the next.
TEST(ReportPaths, Latches)
{
    Reports f("latch_in", R"(
module latch_in (clk, d, q);
  input clk, d;
  output q;
  wire a;
  LATCH_X1 l (.D(d), .G(clk), .Q(a));
  DFF_X1 r (.D(a), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]", "set_clock_latency -source 0.25 clk",
           "set_input_delay 3 -clock clk -clock_fall [get_ports d]"});
    const std::string into = f.setup({"-to", "l/D"}), out = f.setup({"-to", "r/D"});
    EXPECT_NE(into.find("\nBorrows:  1.000"), std::string::npos) << into;
    EXPECT_NE(into.find(" from the next path\n"), std::string::npos) << into;
    EXPECT_NE(out.find("\nStart:    l/D\n"), std::string::npos) << out;
    EXPECT_NE(out.find("  time borrowed before the start\n"), std::string::npos) << out;
    EXPECT_EQ(out.find("Borrows:"), std::string::npos) << out;
    // The amounts add up, with a limit too.
    f.sdc({"set_max_time_borrow 0.5 [get_clocks clk]"});
    const std::string limited = f.setup({"-to", "l/D"});
    EXPECT_NE(limited.find("  borrowing limit of 0.5"), std::string::npos) << limited;
    for (const std::string &text : {into, out, limited})
    {
        std::istringstream lines(text.substr(text.find("\nSlack\n") + 7));
        double sum = 0;
        bool added = false;
        for (std::string line; std::getline(lines, line);)
        {
            double amount = 0;
            if (std::istringstream(line) >> amount)
            {
                if (line.ends_with("  slack"))
                {
                    EXPECT_NEAR(sum, amount, 2e-3) << text;
                    added = true;
                    break;
                }
                sum += amount;
            }
        }
        EXPECT_TRUE(added) << text;
    }
}

TEST(ReportPaths, Status)
{
    Reports f("reg2reg");
    f.sdc({"create_clock -name clk -period 0.1 [get_ports clk]"});
    EXPECT_NE(f.setup({}).find("Status:   fail\n"), std::string::npos);
    EXPECT_NE(f.setup({"-digits", "0"}).find("Status:   fail, by less than the digits shown\n"), std::string::npos);
    EXPECT_NE(f.report({"-check", "hold"}).find("Status:   pass\n"), std::string::npos);
}

TEST(ReportPaths, UnitsAndDigits)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    const auto one = [&](const std::string &text)
    {
        auto paths = parse(text);
        EXPECT_EQ(paths.size(), 1u);
        return paths.empty() ? Printed{} : paths[0];
    };
    const auto load = [](const Printed &p) { return p.tables.at("Data path").front().at("Load"); };
    const std::string ns_text = f.setup({"-to", "out", "-columns", "load", "-digits", "6"});
    EXPECT_NE(ns_text.find("times in ns, loads in pF"), std::string::npos);
    const Printed in_ns = one(ns_text);
    EXPECT_TRUE(in_ns.fields.at("Slack").ends_with(" ns"));
    EXPECT_GT(load(in_ns), 0);
    // The session's units, then the mode's own, which win.
    {
        le::ext::WriteView view = f.session.write("units");
        le::UserUnits units = view.user_units();
        units.time = 1e-6;
        ASSERT_TRUE(view.set_user_units(units));
    }
    const std::string us_text = f.setup({"-to", "out", "-digits", "9"});
    EXPECT_NE(us_text.find("times in us, loads in pF"), std::string::npos);
    EXPECT_NEAR(one(us_text).slack_field(), in_ns.slack_field() / 1000, 2e-9);
    f.sdc({"set_units -time ps -capacitance fF"});
    const std::string ps_text = f.setup({"-to", "out", "-columns", "load"});
    EXPECT_NE(ps_text.find("times in ps, loads in fF"), std::string::npos);
    EXPECT_TRUE(one(ps_text).fields.at("Slack").ends_with(" ps"));
    EXPECT_NEAR(one(ps_text).slack_field(), in_ns.slack_field() * 1000, 1e-3);
    EXPECT_NEAR(load(one(ps_text)), load(in_ns) * 1000, 1e-3);
    // Slack limits are in them too.
    const double ps = in_ns.slack_field() * 1000;
    EXPECT_EQ(parse(f.setup({"-to", "out", "-slack_below", std::format("{}", ps + 1)})).size(), 1u);
    EXPECT_EQ(parse(f.setup({"-to", "out", "-slack_below", std::format("{}", ps - 1)})).size(), 0u);
    EXPECT_EQ(parse(f.setup({"-to", "out", "-slack_above", std::format("{}", ps - 1)})).size(), 1u);
    f.option("report_significant_digits", "5");
    EXPECT_TRUE(std::regex_match(one(f.setup({"-to", "out"})).fields.at("Slack"), std::regex(R"(-?\d+\.\d{5} ps)")));
    // Slews are between the option's thresholds: 10 to 90 % of 0.05.
    f.sdc({"set_units -time ns"});
    // (set_units back to ns: the session's units again.)
    const Printed slews = one(f.setup({"-from", "b", "-columns", "slew", "-split_nets", "-digits", "6"}));
    EXPECT_NEAR(slews.tables.at("Data path").front().at("Slew"), 0.00005, 1e-6);
}

TEST(ReportPaths, Filters)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    auto paths = [&](std::vector<std::string> args)
    {
        args.insert(args.end(), {"-list", "-split_by", "group", "-count", "100", "-per_endpoint", "100"});
        return listed(f.setup(args)).size();
    };
    const auto shown = [&](const std::vector<std::string> &args) { return parse(f.setup(args)).size(); };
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
    EXPECT_EQ(paths({"-in_group", "clk"}) + paths({"-in_group", "auto_async"}), all);
    EXPECT_LT(paths({"-distinct_routes"}), all);
    // One path, or one per group, unless asked; and an abbreviated option.
    EXPECT_EQ(shown({"-to", "r3/D"}), 1u);
    EXPECT_EQ(shown({"-split_by", "group"}), 2u);
    EXPECT_EQ(shown({"-cou", "3"}), 5u); // two endpoints have recovery checks
    EXPECT_EQ(shown({"-count", "3", "-split_by", "group"}), 5u);
    EXPECT_EQ(shown({"-per_endpoint", "2"}), 4u);
    EXPECT_EQ(shown({"-per_endpoint", "2", "-split_by", "group"}), 4u);
    EXPECT_NE(f.setup({"-from", "r3/CK", "-to", "r1/D"}).find("No path found."), std::string::npos);
}

TEST(ReportPaths, Refuses)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{{"-check", "late"},
                                                                                     {"-count", "0"},
                                                                                     {"-per_endpoint", "-1"},
                                                                                     {"-digits", "16"},
                                                                                     {"-scenarios", ""},
                                                                                     {"-in_group", ""},
                                                                                     {"-split_by", ""},
                                                                                     {"-split_by", "group clock"},
                                                                                     {"-columns", ""},
                                                                                     {"-columns", "slew fanout"}})
        EXPECT_TRUE(f.refused(args).starts_with("STA-RPT-001")) << args[0];
    EXPECT_TRUE(f.refused({"-in_group", "nope"}).starts_with("STA-RPT-004"));
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{{"-from", "nope"},
                                                                                     {"-from", ""},
                                                                                     {"-from", "n1"},
                                                                                     {"-from", "net:n1"},
                                                                                     {"-through", "clk_x"},
                                                                                     {"-through", "sta_clock:default/clk"},
                                                                                     {"-to", "pin:nope/A"}})
        EXPECT_TRUE(f.refused(args).starts_with("STA-RPT-003")) << args[0] << " " << args[1] << f.refused(args);
    EXPECT_TRUE(f.refused({"-from", "a", "-rise_from", "b"}).starts_with("STA-SDC-007"));
    // A list has no rows to add these to.
    for (const std::vector<std::string> &args :
         std::vector<std::vector<std::string>>{{"-list", "-with_clocks"}, {"-list", "-with_master_clocks"}, {"-list", "-split_nets"}, {"-list", "-columns", "slew"}})
        EXPECT_TRUE(f.refused(args).starts_with("STA-SDC-007")) << args[1];
    EXPECT_TRUE(f.refused({"-fast"}).starts_with("STA-SDC-002"));
    EXPECT_TRUE(f.refused({"extra"}).starts_with("STA-SDC-008"));
    EXPECT_TRUE(f.refused({"-scenarios", "nope"}).starts_with("STA-SCN-005"));
    // An error the slack gives names its scenario.
    f.sdc({"set_timing_derate -late -pocvm_guardband 1.1"});
    EXPECT_TRUE(f.refused({}).starts_with("STA-SRC-019 scenario default: ")) << f.refused({});
}

TEST(ReportPaths, HierarchicalCells)
{
    Reports f("hier");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    const auto &n = *f.netlist;
    ASSERT_GT(n.hier_instances().size(), 1u);
    const std::string block = n.hier_instances()[1].name;
    EXPECT_FALSE(f.setup({"-from", block}).empty());
    EXPECT_FALSE(f.setup({"-to", "instance:" + block}).empty());
    EXPECT_TRUE(f.refused({"-through", block}).starts_with("STA-RPT-003"));
    ASSERT_FALSE(n.hier_pins().empty());
    const auto &pin = n.hier_pins().front();
    EXPECT_NE(f.refused({"-through", pin.name}).find("hierarchical cell's pin"), std::string::npos);
}

// Several scenarios: the worst of all of them, and each path says whose it is.
TEST(ReportPaths, Scenarios)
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
    const std::string all = f.setup({"-list", "-count", "50", "-per_endpoint", "50", "-split_by", "group"});
    EXPECT_NE(all.find("\nDesign reg2reg, scenarios default, second, times in ns"), std::string::npos) << all;
    EXPECT_NE(all.find("  default  "), std::string::npos);
    EXPECT_NE(all.find("Setup paths in group quick\n"), std::string::npos);
    // The clk groups of both are one, in order.
    EXPECT_EQ(count(all, "Setup paths in group clk\n"), 1u);
    const std::vector<double> slacks = listed(f.setup({"-list", "-count", "12", "-per_endpoint", "50", "-in_group", "clk", "-digits", "6"}));
    EXPECT_EQ(slacks.size(), 12u);
    EXPECT_TRUE(std::ranges::is_sorted(slacks));
    // One path per endpoint over both.
    const auto worst = parse(f.setup({"-count", "50", "-in_group", "clk", "-to", "r3/D"}));
    ASSERT_EQ(worst.size(), 1u);
    EXPECT_EQ(worst[0].fields.at("Scenario"), "second");
    // Only one of them, by name; then its clocks are the only ones.
    const std::string one = f.setup({"-scenarios", "sta_scenario:default"});
    EXPECT_EQ(one.find("second"), std::string::npos);
    EXPECT_NE(one.find("\nDesign reg2reg, scenario default, times"), std::string::npos);
    EXPECT_TRUE(f.refused({"-scenarios", "default", "-from", "quick"}).starts_with("STA-RPT-003"));
    EXPECT_TRUE(f.refused({"-scenarios", "default", "-from", "sta_clock:fast/clk"}).starts_with("STA-RPT-003"));
    // A clock's token is of its own mode.
    const std::string fast = f.setup({"-from", "sta_clock:fast/clk", "-count", "50", "-per_endpoint", "9", "-list"});
    EXPECT_GT(count(fast, "  second  "), 0u);
    EXPECT_EQ(count(fast, "  default  "), 0u) << fast;
    // One list of all groups, each line with its own.
    const std::string sorted = f.setup({"-list", "-count", "50", "-per_endpoint", "50"});
    EXPECT_EQ(count(sorted, "Setup paths\n"), 1u);
    EXPECT_TRUE(std::regex_search(sorted, std::regex("Path +Slack +Check +Group +Scenario +Start +End\n"))) << sorted;
    EXPECT_NE(sorted.find("  quick  "), std::string::npos);
}

// -split_by scenario: each scenario's own lists, each as if it were reported alone.
TEST(ReportPaths, SplitByScenario)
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
    // The slacks of the paths, with their scenarios.
    using Slacks = std::vector<std::pair<std::string, double>>;
    const auto slacks = [&](std::vector<std::string> args, bool list)
    {
        if (std::ranges::find(args, "-check") == args.end())
            args.insert(args.end(), {"-check", "setup"});
        args.insert(args.end(), {"-digits", "6"});
        Slacks out;
        if (!list)
        {
            for (const Printed &p : parse(f.report(args)))
                out.emplace_back(p.fields.at("Scenario"), p.slack_field());
            return out;
        }
        args.push_back("-list");
        std::istringstream lines(f.report(args));
        std::smatch m;
        std::string of;
        for (std::string line; std::getline(lines, line);)
            if (std::regex_search(line, m, std::regex(R"(^ *\d+ +(-?\d+\.\d{6})  .*?(?:  (default|second)  .*)?$)")))
                out.emplace_back(m[2].matched ? m[2].str() : of, std::stod(m[1]));
            else if (std::regex_search(line, m, std::regex(R"(scenario (default|second)[,\n]?)")))
                of = m[1];
        return out;
    };
    for (const bool list : {false, true})
        for (const bool by_group : {false, true})
        {
            SCOPED_TRACE(std::format("{} {}", list, by_group));
            auto with = [&](std::initializer_list<std::string> more, bool by_scenario)
            {
                std::vector<std::string> args{"-count", "3", "-per_endpoint", "2", "-check", "both"};
                args.insert(args.end(), more);
                if (by_group || by_scenario)
                    args.insert(args.end(), {"-split_by", !by_scenario ? "group" : by_group ? "group scenario" : "scenario"});
                return slacks(args, list);
            };
            const Slacks each = with({}, true), first = with({"-scenarios", "default"}, false), second = with({"-scenarios", "second"}, false);
            Slacks both = first;
            both.insert(both.end(), second.begin(), second.end());
            EXPECT_FALSE(first.empty());
            EXPECT_FALSE(second.empty());
            EXPECT_EQ(each, both);
            // Alone it changes nothing; together the limits are for both.
            EXPECT_EQ(with({"-scenarios", "default"}, true), first);
            EXPECT_NE(with({}, false), each);
        }
    EXPECT_NE(f.setup({"-list", "-split_by", "scenario group"}).find("\nSetup paths in group clk in scenario second\n"), std::string::npos);
    // Together is one list over all scenarios and groups, worst first.
    std::set<std::string> from;
    std::vector<double> together;
    for (const auto &[name, slack] : slacks({"-count", "20", "-per_endpoint", "2"}, true))
    {
        from.insert(name);
        together.push_back(slack);
    }
    EXPECT_EQ(from.size(), 2u);
    EXPECT_GT(together.size(), 10u);
    EXPECT_TRUE(std::ranges::is_sorted(together));
    // The limits count in each list: the worst path overall, or of each scenario.
    const auto worst = [](const Slacks &all) { return std::ranges::min(all, {}, &Slacks::value_type::second).second; };
    const Slacks grouped = slacks({"-count", "1", "-split_by", "group"}, false), overall = slacks({"-count", "1", "-in_group", "clk"}, false);
    EXPECT_EQ(grouped.size(), 2u); // clk, auto_async
    ASSERT_EQ(overall.size(), 1u);
    EXPECT_EQ(overall[0].second, worst(grouped));
    EXPECT_EQ(slacks({"-count", "1", "-split_by", "scenario group"}, false).size(), 3u); // the second has no reset paths
    const Slacks each = slacks({"-count", "1", "-in_group", "clk", "-split_by", "scenario"}, false);
    ASSERT_EQ(each.size(), 2u);
    EXPECT_EQ(worst(each), overall[0].second);
    EXPECT_EQ(slacks({"-count", "1", "-check", "both"}, false).size(), 4u);
    EXPECT_EQ(slacks({"-count", "7", "-per_endpoint", "7", "-to", "clk"}, false).size(), 7u + 4u); // and the resets' transitions
    // The N worst of a kind, whichever group and scenario they are in.
    const Slacks most = slacks({"-count", "400", "-per_endpoint", "400", "-in_group", "clk"}, false), few = slacks({"-count", "9", "-per_endpoint", "400", "-in_group", "clk"}, false);
    ASSERT_GT(most.size(), 12u);
    EXPECT_TRUE(std::ranges::equal(few, std::span(most).first(9)));
    // A scenario with nothing to list says so, first or last.
    for (const char *clock : {"sta_clock:default/clk", "sta_clock:fast/clk"})
    {
        const std::string one = f.setup({"-split_by", "scenario", "-from", clock});
        const std::string other = clock == std::string("sta_clock:fast/clk") ? "default" : "second";
        EXPECT_NE(one.find("No path found in scenario " + other + ".\n"), std::string::npos) << one;
        EXPECT_EQ(count(one, "No path found"), 1u);
        // The slow scenario's worst setup and recovery, the fast one's setup: it has no reset paths.
        EXPECT_EQ(parse(one).size(), other == "second" ? 2u : 1u);
    }
}

// A scenario only analysed for setup has no hold paths to report.
TEST(ReportPaths, ScenarioAnalyses)
{
    Reports f("reg2reg");
    constrain_reg2reg(f);
    EXPECT_EQ(parse(f.report({"-check", "both", "-split_by", "group"})).size(), 4u);
    {
        le::ext::WriteView view = f.session.write("setup only");
        ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.hold = false}));
    }
    const auto both = parse(f.report({"-check", "both", "-split_by", "group"}));
    ASSERT_EQ(both.size(), 2u);
    EXPECT_EQ(both[0].fields.at("Check"), "setup");
    EXPECT_EQ(both[1].fields.at("Check"), "recovery");
    EXPECT_NE(f.report({"-check", "hold"}).find("No path found."), std::string::npos);
}

// With no option there is the worst of every kind, so that none is hidden by another.
TEST(ReportPaths, EveryKindOfCheck)
{
    EveryCheck f;
    const auto kinds = [&](const std::vector<std::string> &args)
    {
        std::vector<std::string> out;
        for (const Printed &p : parse(f.report(args)))
            out.push_back(p.fields.at("Check").substr(0, p.fields.at("Check").find(" against")));
        return out;
    };
    EXPECT_EQ(kinds({}), every_kind);
    EXPECT_EQ(kinds({"-check", "setup"}), (std::vector<std::string>(every_kind.begin(), every_kind.begin() + 5)));
    EXPECT_EQ(kinds({"-check", "hold"}), (std::vector<std::string>(every_kind.begin() + 5, every_kind.begin() + 10)));
    EXPECT_EQ(kinds({"-check", "both"}), (std::vector<std::string>(every_kind.begin(), every_kind.begin() + 10)));
    EXPECT_EQ(kinds({"-check", "setup hold"}), kinds({"-check", "both"}));
    EXPECT_EQ(kinds({"-check", "pulse_width"}), (std::vector<std::string>{"high pulse width", "low pulse width"}));
    EXPECT_EQ(kinds({"-check", "skew period"}), (std::vector<std::string>{"minimum period", "largest skew"}));
    // Each is the worst of its kind, and what is asked of a list holds in each.
    const auto worst = parse(f.report({"-digits", "9"}));
    std::map<std::string, std::vector<double>> each;
    for (const Printed &p : parse(f.report({"-count", "100", "-per_endpoint", "20", "-digits", "9"})))
        each[p.fields.at("Check")].push_back(p.slack_field());
    ASSERT_EQ(worst.size(), 14u);
    for (const Printed &p : worst)
    {
        const std::vector<double> &all = each.at(p.fields.at("Check"));
        EXPECT_TRUE(std::ranges::is_sorted(all));
        EXPECT_EQ(p.slack_field(), all.front()) << p.fields.at("Check");
    }
    // One that fails is there whatever the others' slack.
    f.sdc({"set_max_delay 0.01 -to [get_pins r3/D]"});
    EXPECT_EQ(kinds({}), every_kind);
}

// The clocks' own checks: amounts that add up, over the same clock paths as others'.
TEST(ReportPaths, ClockChecksAddUp)
{
    EveryCheck f;
    const auto checks = parse(f.report({"-check", "pulse_width period skew", "-with_clocks", "-count", "50", "-digits", "9"}));
    ASSERT_EQ(checks.size(), 4u); // r2's three and the skew
    for (const Printed &p : checks)
    {
        const std::string kind = p.fields.at("Check");
        SCOPED_TRACE(kind);
        double sum = 0;
        for (const auto &[amount, name] : p.slack)
            sum += name == "slack" ? 0 : amount;
        EXPECT_NEAR(sum, p.slack.back().first, 1e-8);
        EXPECT_EQ(p.slack.back().first, p.slack_field());
        EXPECT_EQ(p.fields.at("Group"), "clk");
        EXPECT_EQ(p.fields.at("End"), kind == "largest skew" ? "two/C2" : "r2/CK");
        EXPECT_EQ(p.fields.at("Start"), kind == "largest skew" ? "two/C1" : "r2/CK");
        EXPECT_FALSE(p.tables.contains("Data path"));
        if (kind == "minimum period")
        {
            EXPECT_TRUE(p.tables.empty());
            continue;
        }
        const auto latency = std::ranges::find_if(p.slack, [](const auto &l) { return l.second.starts_with("clock latency"); });
        ASSERT_NE(latency, p.slack.end());
        std::smatch m;
        ASSERT_TRUE(std::regex_match(latency->second, m, std::regex(R"(clock latency: (\S+) at end, (\S+) at start)")));
        const auto &start = p.tables.at("Start clock path"), &end = p.tables.at("End clock path");
        EXPECT_EQ(start.back().at("Total"), std::stod(m[2]));
        EXPECT_EQ(end.back().at("Total"), std::stod(m[1]));
        // The edges that make it, with their transitions at the pins.
        const std::string opens = kind == "low pulse width" ? "fall" : "rise", closes = kind == "high pulse width" ? "fall" : "rise";
        EXPECT_EQ(p.fields.at("Clocks"), "clk " + opens + " to clk " + closes);
        EXPECT_TRUE(start.back().cells.at("Properties").starts_with(opens));
        EXPECT_TRUE(end.back().cells.at("Properties").starts_with(closes));
        // Late and early the other way round for a maximum.
        const bool skew = kind == "largest skew";
        EXPECT_NEAR(start.front().at("Total"), skew ? 0.03 : 0.05, 1e-9);
        EXPECT_NEAR(end.front().at("Total"), skew ? 0.05 : 0.03, 1e-9);
    }
    // With statistical timing the clocks' variation has a line of its own.
    {
        EveryCheck s;
        s.vary_all();
        const auto varied = parse(s.report({"-check", "pulse_width period skew", "-count", "50", "-digits", "9"}));
        ASSERT_EQ(varied.size(), 4u);
        for (const Printed &p : varied)
        {
            SCOPED_TRACE(p.fields.at("Check"));
            double sum = 0;
            for (const auto &[amount, name] : p.slack)
                sum += name == "slack" ? 0 : amount;
            EXPECT_NEAR(sum, p.slack.back().first, 1e-8);
            const auto line = std::ranges::find(p.slack, "variation of the clock latencies", [](const auto &l) { return l.second; });
            EXPECT_EQ(line != p.slack.end(), p.fields.at("Check") != "minimum period");
        }
    }
    // What a minimum was set on.
    const auto from = [&](const char *command, const char *text)
    {
        f.sdc({command});
        EXPECT_NE(f.report({"-check", "pulse_width"}).find(text), std::string::npos) << f.report({"-check", "pulse_width"});
        ASSERT_TRUE(f.session.write().undo());
    };
    EXPECT_NE(f.report({"-check", "pulse_width"}).find("minimum high pulse width, from the library\n"), std::string::npos);
    EXPECT_NE(f.report({"-check", "period"}).find("minimum period, from the library\n"), std::string::npos);
    EXPECT_NE(f.report({"-check", "skew"}).find("largest skew, from the library\n"), std::string::npos);
    from("set_min_pulse_width -high 0.6", "minimum high pulse width, set on the design\n");
    from("set_min_pulse_width -high 0.6 clk", "minimum high pulse width, set on clock clk\n");
    from("set_min_pulse_width -low 0.6 [get_cells r2]", "minimum low pulse width, set on cell r2\n");
    from("set_min_pulse_width -low 0.6 [get_pins r2/CK]", "minimum low pulse width, set on the pin\n");
}

// The clock paths behind them, whatever the clock: generated, ideal, behind a derate,
// or a pulse generator's, where one edge at the source makes both at the pin.
TEST(ReportPaths, ClockChecksOfOtherClocks)
{
    const char *const shaper = R"(
module shaper (clk, d, q);
  input clk, d;
  output q;
  wire n, k;
  INV_X1 i (.A(clk), .Z(n));
  XOR2_X1 x (.A(clk), .B(n), .Z(k));
  DFF_X1 r (.D(d), .CK(k), .Q(q));
endmodule
)";
    struct Case
    {
        const char *design, *text;
        std::vector<const char *> sdc;
        bool ideal = false;
    };
    const std::vector<Case> cases{
        {"multiclock", "", {}},
        {"multiclock", "", {"set_drive 1 [get_ports clk_a]", "set_timing_derate -late 1.1", "set_timing_derate -early 0.9", "set_clock_latency -source -late 0.4 div2"}},
        {"multiclock", "", {"set_clock_latency 0.3 [all_clocks]", "set_clock_latency -source -late 0.1 clk_a"}, true},
        {"shaper", shaper, {"create_clock -name clk -period 4 -waveform {0 1} [get_ports clk]", "set_propagated_clock clk", "set_sense -pulse rise_triggered_high_pulse [get_pins x/Z]",
                            "set_clock_jitter -clock clk -cycle 0.05 -duty_cycle 0.03"}},
        {"reg2reg", "", {"create_clock -name clk -period 5 -waveform {0 1 2 2.5} [get_ports clk]", "set_propagated_clock clk"}},
    };
    std::size_t masters = 0;
    for (const Case &c : cases)
    {
        Reports f(c.design, c.text);
        if (std::string(c.design) == "multiclock")
        {
            constrain_multiclock(f);
            f.sdc({"set_case_analysis 1 [get_ports sel]"}); // the divided clock at rm
        }
        if (c.ideal)
            STA_DELETE(f, propagated_clock, propagated_clocks, all_objects);
        for (const char *command : c.sdc)
            f.sdc({command});
        f.sdc({"set_min_pulse_width 0.05"});
        for (const char *with : {"-with_clocks", "-with_master_clocks"})
        {
            const std::string text = f.report({"-check", "pulse_width", "-count", "50", "-digits", "9", with});
            const auto checks = parse(text);
            ASSERT_FALSE(checks.empty()) << c.design;
            for (const Printed &p : checks)
            {
                SCOPED_TRACE(std::format("{} {} {} {}", c.design, with, p.fields.at("Check"), p.fields.at("End")));
                double sum = 0;
                for (const auto &[amount, name] : p.slack)
                    sum += name == "slack" ? 0 : amount;
                EXPECT_NEAR(sum, p.slack.back().first, 1e-8);
                for (const auto &[title, table] : p.tables)
                {
                    double total = table.front().at("Total");
                    masters += table.front().cells.at("Pin") == "clk_a" && p.fields.at("Group") == "div2";
                    for (std::size_t r = 1; r < table.size(); ++r)
                    {
                        total += table[r].at("Cell") + table[r].at("Wire");
                        const std::string properties = table[r].cells.at("Properties");
                        if (const std::size_t at = properties.find("ideal latency "); at != std::string::npos)
                            total += std::stod(properties.substr(at + 14));
                        EXPECT_NEAR(table[r].at("Total"), total, 5e-9 * static_cast<double>(r + 1)) << title;
                    }
                }
                const auto latency = std::ranges::find_if(p.slack, [](const auto &l) { return l.second.starts_with("clock latency"); });
                std::smatch m;
                ASSERT_TRUE(latency != p.slack.end() && std::regex_match(latency->second, m, std::regex(R"(clock latency: (\S+) at end, (\S+) at start)")));
                EXPECT_EQ(p.tables.at("Start clock path").back().at("Total"), std::stod(m[2]));
                EXPECT_EQ(p.tables.at("End clock path").back().at("Total"), std::stod(m[1]));
            }
            if (std::string(c.design) == "shaper")
            {
                EXPECT_NE(text.find("same edge of clk\n"), std::string::npos) << text;
                EXPECT_NE(text.find("one period of clk\n"), std::string::npos) << text;
            }
        }
    }
    EXPECT_GT(masters, 0u);
}

TEST(ReportPaths, ClockChecksFilters)
{
    EveryCheck f;
    const std::vector<std::string> kinds{"-check", "pulse_width period skew"};
    const auto shown = [&](std::vector<std::string> args)
    {
        args.insert(args.begin(), kinds.begin(), kinds.end());
        return parse(f.report(args)).size();
    };
    EXPECT_EQ(shown({}), 4u);
    EXPECT_EQ(shown({"-to", "r2/CK"}), 3u);
    EXPECT_EQ(shown({"-to", "r2"}), 3u);
    EXPECT_EQ(shown({"-to", "r2/D"}), 0u);
    EXPECT_EQ(shown({"-to", "two"}), 1u);
    EXPECT_EQ(shown({"-to", "clk"}), 4u);
    // By the edge that ends it, or either for a period.
    EXPECT_EQ(shown({"-rise_to", "r2/CK"}), 2u);
    EXPECT_EQ(shown({"-fall_to", "clk"}), 2u);
    // No path goes from or through anything to them.
    EXPECT_EQ(shown({"-from", "clk"}), 0u);
    EXPECT_EQ(shown({"-through", "c0/Z"}), 0u);
    EXPECT_EQ(shown({"-in_group", "clk"}), 4u);
    EXPECT_EQ(shown({"-in_group", "auto_async"}), 0u);
    EXPECT_EQ(shown({"-split_by", "group scenario"}), 4u);
    const auto all = parse(f.report({"-check", "pulse_width period skew", "-digits", "9"}));
    std::size_t failing = 0;
    for (const Printed &p : all)
        failing += p.slack_field() < 0;
    EXPECT_GT(failing, 0u);
    EXPECT_LT(failing, 4u);
    EXPECT_EQ(shown({"-slack_below", "0"}), failing);
    EXPECT_EQ(shown({"-slack_above", "0"}), 4 - failing);
    EXPECT_EQ(shown({"-slack_below", "10"}), 4u);
    // Several pins, worst first, as many as asked for.
    f.sdc({"set_min_pulse_width 0.1"});
    const auto high = [&](const char *count) { return listed(f.report({"-check", "pulse_width", "-list", "-count", count})).size(); };
    EXPECT_EQ(high("1"), 2u);
    EXPECT_EQ(high("3"), 6u);
}

// Each pin once over the scenarios, or in each with -split_by.
TEST(ReportPaths, ClockChecksOfScenarios)
{
    EveryCheck f;
    {
        le::ext::WriteView view = f.session.write("second");
        auto data = *view.root().get_sta_scenario(f.scenario);
        data.name = "second";
        data.mode = *sta::model::ensure_mode(view, "fast");
        ASSERT_TRUE(view.create_sta_scenario(data));
        f.mode = data.mode;
    }
    f.sdc({"create_clock -name clk -period 0.7 -waveform {0 0.5} [get_ports clk]"});
    const auto of = [&](std::vector<std::string> args)
    {
        args.insert(args.end(), {"-check", "pulse_width", "-count", "9"});
        std::vector<std::string> out;
        for (const Printed &p : parse(f.report(args)))
            out.push_back(p.fields.at("Check").substr(0, p.fields.at("Check").find(' ')) + " " + p.fields.at("Scenario"));
        return out;
    };
    EXPECT_EQ(of({}), (std::vector<std::string>{"high default", "low second"}));
    EXPECT_EQ(of({"-per_endpoint", "2"}), (std::vector<std::string>{"high default", "high second", "low second", "low default"}));
    EXPECT_EQ(of({"-split_by", "scenario"}), (std::vector<std::string>{"high default", "low default", "high second", "low second"}));
}

// The first table points at each kind's worst, wherever that is.
TEST(ReportPaths, Summary)
{
    EveryCheck f;
    for (const std::vector<std::string> &args : std::vector<std::vector<std::string>>{{}, {"-count", "3", "-per_endpoint", "2"}, {"-count", "2", "-split_by", "group"}})
    {
        const std::string text = f.report(args);
        const auto paths = parse(text);
        std::istringstream lines(text.substr(text.find("Summary\n"), text.find("Path 0\n") - text.find("Summary\n")));
        std::vector<std::string> kinds;
        std::smatch m;
        for (std::string line; std::getline(lines, line);)
            if (std::regex_match(line, m, std::regex(R"( *(-?\d+\.\d+) +(pass|fail) +(\d+) +(.*))")))
            {
                const Printed &p = paths.at(std::stoul(m[3]));
                kinds.push_back(m[4]);
                EXPECT_TRUE(p.fields.at("Check").starts_with(m[4].str())) << line;
                EXPECT_EQ(p.slack_field(), std::stod(m[1]));
                EXPECT_EQ(p.fields.at("Status"), m[2]);
                for (const Printed &other : paths)
                    if (other.fields.at("Check") == p.fields.at("Check"))
                        EXPECT_GE(other.slack_field(), p.slack_field());
            }
        EXPECT_EQ(kinds, every_kind);
    }
    // One kind alone needs none.
    EXPECT_EQ(f.report({"-check", "period"}).find("Summary"), std::string::npos);
    // Pins that can't be checked are counted, for the whole design only.
    f.sdc({"set_min_pulse_width 0.1 [get_pins r1/D]"});
    EXPECT_NE(f.report({}).find("Not checked: 1 clock pin whose pulse, period or skew isn't known (sta_clock_pulses).\n"), std::string::npos) << f.report({});
    EXPECT_EQ(f.report({"-to", "r1"}).find("Not checked"), std::string::npos);
    EXPECT_EQ(f.report({"-check", "setup"}).find("Not checked"), std::string::npos);
}
