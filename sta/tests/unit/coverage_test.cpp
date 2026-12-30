// Which checks are never timed and why, and sta_coverage (plan §5.8.9): a design for each
// reason, with the check before and after what makes it so.

#include "model/analysis.hpp"
#include "report/coverage.hpp"
#include "report_fixture.hpp"
#include "search/coverage.hpp"
#include "upf_lines.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;

    struct Coverage : TextReports
    {
        using TextReports::TextReports;

        std::string report(std::vector<std::string> args = {})
        {
            return body(sta::report::coverage, args);
        }

        // Every check that is never timed: "kind pin [< the pin it is against]", and "reason set-at cause".
        std::map<std::string, std::string> never(std::vector<std::string> args = {})
        {
            args.insert(args.end(), {"-count", "1000"});
            std::istringstream lines(report(args));
            std::map<std::string, std::string> out;
            std::string line, title, reason;
            int rules = 3; // seen since the title
            std::vector<std::size_t> columns;
            while (std::getline(lines, line))
            {
                if (line.starts_with("==="))
                {
                    if (++rules == 1)
                        reason = title.substr(0, title.find(':'));
                }
                else if (rules == 1)
                {
                    columns.clear();
                    for (const char *name : {"Kind", "Cause", "Against", "Pin", "Set at"})
                        columns.push_back(line.find(name));
                }
                else if (rules == 2 && columns[0] == 0 && columns[2] != std::string::npos)
                {
                    const auto cell = [&](std::size_t k)
                    {
                        const std::string text = line.substr(columns[k], k + 1 < columns.size() ? columns[k + 1] - columns[k] : std::string::npos);
                        return text.substr(0, text.find_last_not_of(' ') + 1);
                    };
                    const std::string check = cell(0) + " " + cell(3) + (cell(2) == "-" ? "" : " < " + cell(2));
                    EXPECT_TRUE(out.emplace(check, reason + " " + cell(4) + " " + cell(1)).second) << check << " twice";
                }
                else if (rules >= 3 && !line.empty())
                {
                    title = line;
                    rules = 0;
                }
            }
            return out;
        }
        std::string why(const std::string &check)
        {
            const auto all = never();
            const auto it = all.find(check);
            return it == all.end() ? "" : it->second;
        }
        // "checks timed never" of a kind, a domain or "all".
        std::string numbers(const std::string &name, const std::vector<std::string> &args = {})
        {
            const auto words = row(report(args), name);
            return words.size() < 4 ? "" : words[0] + " " + words[1] + " " + words[2];
        }
    };
    using Never = std::map<std::string, std::string>;

    const std::vector<const char *> reg2reg_all{"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports {a b rst_n}]", "set_output_delay 0.1 -clock clk [get_ports out]"};
    struct Reg2reg : Coverage
    {
        Reg2reg() : Coverage("reg2reg")
        {
            for (const char *line : reg2reg_all)
                sdc({line});
        }
    };
}

TEST(Coverage, AllTimed)
{
    Reg2reg f;
    EXPECT_EQ(f.never(), Never{});
    EXPECT_EQ(f.numbers("setup"), "3 3 0");
    EXPECT_EQ(f.numbers("hold"), "3 3 0");
    EXPECT_EQ(f.numbers("recovery"), "2 2 0");
    EXPECT_EQ(f.numbers("removal"), "2 2 0");
    EXPECT_EQ(f.numbers("output_setup"), "1 1 0");
    EXPECT_EQ(f.numbers("output_hold"), "1 1 0");
    EXPECT_EQ(f.report().find("Why the others"), std::string::npos);
    EXPECT_NE(f.report().find("100.0"), std::string::npos);
    EXPECT_EQ(f.report().find("Power domains"), std::string::npos);
}

TEST(Coverage, WithoutConstraints)
{
    Coverage f("reg2reg");
    const Never all = f.never();
    EXPECT_EQ(all.at("setup r1/D < r1/CK"), "no_clock - clk");
    EXPECT_EQ(all.at("recovery r3/RN < r3/CK"), "no_clock - clk");
    EXPECT_EQ(all.at("output_setup out"), "no_delay - out");
    // The numbers add up.
    const std::string text = f.report();
    std::size_t kinds = 0, reasons = 0;
    std::istringstream lines(text);
    std::string line;
    int section = 0;
    while (std::getline(lines, line))
    {
        section += line.starts_with("Checks that") || line.starts_with("Why the others") || line.starts_with("Causes");
        std::istringstream words(line);
        std::size_t checks = 0, timed = 0, never = 0;
        std::string name, percent;
        if (section == 1 && words >> checks >> timed >> never >> percent >> name)
        {
            EXPECT_EQ(checks, timed + never) << line;
            if (name == "all")
                EXPECT_EQ(never, kinds);
            else
                kinds += never;
        }
        if (std::istringstream again(line); section == 2 && again >> checks)
            reasons += checks;
    }
    EXPECT_EQ(kinds, all.size());
    EXPECT_EQ(reasons, all.size());
}

TEST(Coverage, NoDelay)
{
    Coverage f("reg2reg");
    f.sdc({reg2reg_all[0], "set_input_delay 0.1 -clock clk -max [get_ports a]", "set_input_delay 0.1 [get_ports b]", "set_output_delay 0.1 -clock clk -min [get_ports out]"});
    Never all = f.never();
    EXPECT_FALSE(all.contains("setup r1/D < r1/CK"));
    EXPECT_EQ(all.at("hold r1/D < r1/CK"), "no_delay t.sdc:1 set_input_delay on a without -min");
    EXPECT_EQ(all.at("setup r2/D < r2/CK"), "delay_without_clock t.sdc:1 set_input_delay on b");
    EXPECT_EQ(all.at("recovery r1/RN < r1/CK"), "no_delay - rst_n");
    EXPECT_EQ(all.at("output_setup out"), "no_delay t.sdc:1 set_output_delay on out without -max");
    EXPECT_FALSE(all.contains("output_hold out"));
    // A maximum delay needs no clock.
    f.sdc({"set_max_delay 1 -to [get_pins r2/D]"});
    EXPECT_EQ(f.why("setup r2/D < r2/CK"), "");
    f.sdc({"set_output_delay 0.1 [get_ports out]"});
    EXPECT_EQ(f.why("output_hold out"), "delay_without_clock t.sdc:1 set_output_delay on out");
}

TEST(Coverage, FalsePath)
{
    Reg2reg f;
    // Ends at its -to; is dropped on the way, at its -through; for hold only; and from a clock.
    f.sdc({"set_false_path -to [get_pins r1/D]"});
    EXPECT_EQ(f.never(), (Never{{"setup r1/D < r1/CK", "false_path t.sdc:1 set_false_path to r1/D"}, {"hold r1/D < r1/CK", "false_path t.sdc:1 set_false_path to r1/D"}}));
    f.undo();
    EXPECT_EQ(f.never(), Never{});
    f.sdc({"set_false_path -from [get_ports a]"});
    EXPECT_EQ(f.why("setup r1/D < r1/CK"), "false_path t.sdc:1 set_false_path from a");
    f.undo();
    f.sdc({"set_false_path -through [get_pins g2/Z]"});
    EXPECT_EQ(f.why("setup r3/D < r3/CK"), "false_path t.sdc:1 set_false_path through g2/Z");
    f.undo();
    f.sdc({"set_false_path -hold -to [get_pins r3/D]"});
    EXPECT_EQ(f.never(), (Never{{"hold r3/D < r3/CK", "false_path t.sdc:1 set_false_path to r3/D"}}));
    f.undo();
    f.sdc({"set_false_path -from [get_clocks clk]"});
    EXPECT_EQ(f.why("output_setup out"), "false_path t.sdc:1 set_false_path from clk");
    f.undo();
    // One of two ways, and one of two transitions: it is timed.
    f.sdc({"set_false_path -through [get_pins g1/A]", "set_false_path -rise_to [get_pins r1/D]"});
    EXPECT_EQ(f.never(), Never{});
}

TEST(Coverage, Constant)
{
    Reg2reg f;
    f.sdc({"set_case_analysis 1 [get_ports rst_n]"});
    const std::string by = "constant t.sdc:1 set_case_analysis on rst_n";
    EXPECT_EQ(f.why("recovery r1/RN < r1/CK"), by);
    EXPECT_EQ(f.why("removal r3/RN < r3/CK"), by);
    EXPECT_EQ(f.why("setup r3/D < r3/CK"), "");
    f.undo();
    f.sdc({"set_logic_zero [get_ports a]"});
    EXPECT_EQ(f.why("setup r1/D < r1/CK"), "constant t.sdc:1 set_logic on a");
    f.undo();
    f.sdc({"set_case_analysis 0 [get_ports clk]"});
    EXPECT_EQ(f.why("setup r3/D < r3/CK"), "constant t.sdc:1 set_case_analysis on clk");
    // The way to it: neither input passes anything.
    Coverage g("tied", R"(
module tied (clk, d, q);
  input clk, d;
  output q;
  wire one, n;
  TIEHI_X1 tie (.Z(one));
  DFF_X1 r1 (.D(one), .CK(clk), .Q(n));
  DFF_X1 r2 (.D(d), .CK(clk), .Q(q));
endmodule
)");
    g.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_EQ(g.why("setup r1/D < r1/CK"), "constant - tie cell TIEHI_X1");
    EXPECT_EQ(g.why("setup r2/D < r2/CK"), "no_delay - d");
}

TEST(Coverage, Disabled)
{
    Reg2reg f;
    // The check itself, an arc on the way, and the clock's.
    f.sdc({"set_disable_timing [get_cells r1] -from CK -to D"});
    EXPECT_EQ(f.why("setup r1/D < r1/CK"), "disabled t.sdc:1 set_disable_timing r1 from CK to D");
    f.undo();
    f.sdc({"set_disable_timing [get_cells g2]"});
    EXPECT_EQ(f.why("setup r3/D < r3/CK"), "disabled t.sdc:1 set_disable_timing g2");
    f.undo();
    f.sdc({"set_disable_timing [get_pins ckb/A]"});
    EXPECT_EQ(f.why("setup r2/D < r2/CK"), "disabled t.sdc:1 set_disable_timing ckb/A");
}

TEST(Coverage, ClocksApartAndMissing)
{
    Coverage f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]"});
    EXPECT_EQ(f.why("setup rb/D < rb/CK"), "no_clock - clk_b");
    f.sdc({"create_clock -name clk_b -period 1 [get_ports clk_b]"});
    EXPECT_EQ(f.why("setup rb/D < rb/CK"), "");
    f.sdc({"set_clock_groups -asynchronous -group clk_a -group clk_b"});
    EXPECT_EQ(f.why("setup rb/D < rb/CK"), "clocks_apart t.sdc:1 set_clock_groups {clk_a}, {clk_b}");
    // The divided clock isn't defined, and the mux passes only that one.
    f.sdc({"set_case_analysis 1 [get_ports sel]"});
    EXPECT_EQ(f.why("setup rm/D < rm/CK"), "no_clock - div/Q");
    f.sdc({"create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    EXPECT_EQ(f.why("setup rm/D < rm/CK"), "");
}

TEST(Coverage, Stopped)
{
    Reg2reg f;
    f.sdc({"set_sense -type clock -stop_propagation [get_pins ckb/Z]"});
    EXPECT_EQ(f.why("setup r2/D < r2/CK"), "stopped t.sdc:1 set_sense on ckb/Z");
    f.undo();
    // As data it stops clocks only.
    Coverage g("clock_data", R"(
module clock_data (clk, q);
  input clk;
  output q;
  wire n;
  BUF_X1 b (.A(clk), .Z(n));
  DFF_X1 r (.D(n), .CK(clk), .Q(q));
endmodule
)");
    g.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_EQ(g.why("setup r/D < r/CK"), "");
    g.sdc({"set_sense -type data -stop_propagation [get_pins b/Z]"});
    EXPECT_EQ(g.why("setup r/D < r/CK"), "stopped t.sdc:1 set_sense on b/Z");
}

// Data ends where a clock is defined, and the clock goes on as data.
TEST(Coverage, ClockSource)
{
    Reg2reg f;
    f.sdc({"create_clock -name late -period 1 [get_pins r1/D]"});
    EXPECT_EQ(f.why("setup r1/D < r1/CK"), "");
    f.sdc({"set_sense -type data -stop_propagation [get_pins r1/D]"});
    EXPECT_EQ(f.why("setup r1/D < r1/CK"), "stopped t.sdc:1 set_sense on r1/D");
}

TEST(Coverage, WhatTheDesignLacks)
{
    Coverage f("lacking", R"(
module lacking (clk, d, q, z);
  input clk, d;
  output q, z;
  wire n1, n2, n3, n4, open;
  DFF_X1 r1 (.D(open), .CK(clk), .Q(n1));
  UNKNOWN box (.A(n1), .Z(n2));
  DFF_X1 r2 (.D(n2), .CK(clk), .Q(q));
  DFF_X1 r3 (.CK(clk), .Q());
endmodule
module UNKNOWN (A, Z);
  input A;
  output Z;
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    const Never all = f.never();
    EXPECT_EQ(all.at("setup r1/D < r1/CK"), "not_connected - r1/D");
    EXPECT_EQ(all.at("setup r3/D < r3/CK"), "not_connected - r3/D");
    EXPECT_EQ(all.at("output_setup z"), "no_delay - z");
    EXPECT_EQ(all.at("setup r2/D < r2/CK"), "black_box - box");
}

TEST(Coverage, PresetAndClear)
{
    Coverage f("preset", R"(
module preset (clk, rst_n, d, q);
  input clk, rst_n, d;
  output q;
  wire n;
  DFFR_X1 r1 (.D(d), .CK(d), .RN(rst_n), .Q(n));
  DFF_X1 r2 (.D(n), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0 -clock clk [get_ports rst_n]", "set_disable_timing [get_cells r1] -from CK -to Q"});
    // What the user switched off goes before what sta leaves out.
    EXPECT_EQ(f.why("setup r2/D < r2/CK"), "disabled t.sdc:1 set_disable_timing r1 from CK to Q");
    f.option("async_pin_to_output_paths", "true");
    EXPECT_EQ(f.why("setup r2/D < r2/CK"), "");
}

// Cells that don't have an arc or a time, or only a clear arc to their output.
TEST(Coverage, WhatTheLibraryLacks)
{
    const auto arc = [](const char *from, const char *type)
    {
        return std::string("timing () { related_pin : \"") + from + "\"; timing_type : " + type + R"(; timing_sense : positive_unate; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.1"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } })";
    };
    Coverage f("few", R"(
module CLR_X1 (RN, Q);
  input RN;
  output Q;
endmodule
module DEAD_X1 (A, Z);
  input A;
  output Z;
endmodule
module NOHOLD_X1 (CK, D, Q);
  input CK, D;
  output Q;
endmodule
module few (clk, a, q);
  input clk, a;
  output q;
  wire n1, n2;
  CLR_X1 c (.RN(a), .Q(n1));
  DEAD_X1 z (.A(a), .Z(n2));
  DFF_X1 r1 (.D(n1), .CK(clk));
  DFF_X1 r2 (.D(n2), .CK(clk));
  NOHOLD_X1 r3 (.D(a), .CK(clk), .Q(q));
endmodule
)",
               {"library (few) {\n  time_unit : \"1ns\"; capacitive_load_unit (1, pf);\n"
                "  cell (CLR_X1) { pin (RN) { direction : input; capacitance : 0.001; } pin (Q) { direction : output; " +
                arc("RN", "clear") + " } }\n" + R"(
  cell (DEAD_X1) { pin (A) { direction : input; capacitance : 0.001; } pin (Z) { direction : output; function : "A"; } }
  cell (NOHOLD_X1) { ff (IQ, IQN) { clocked_on : "CK"; next_state : "D"; }
    pin (CK) { direction : input; clock : true; capacitance : 0.001; }
    pin (D) { direction : input; capacitance : 0.001;
      timing () { related_pin : "CK"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.1"); } fall_constraint (scalar) { values ("0.1"); } }
      timing () { related_pin : "CK"; timing_type : hold_rising; } }
    pin (Q) { direction : output; function : "IQ"; )" +
                arc("CK", "rising_edge") + " } }\n}\n"});
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports a]"});
    const Never all = f.never();
    EXPECT_EQ(all.at("setup r1/D < r1/CK"), "preset_clear - c/Q");
    EXPECT_EQ(all.at("setup r2/D < r2/CK"), "no_library_time - -");
    EXPECT_EQ(all.at("hold r3/D < r3/CK"), "no_library_time - -");
    EXPECT_FALSE(all.contains("setup r3/D < r3/CK"));
    f.option("async_pin_to_output_paths", "true");
    EXPECT_EQ(f.why("setup r1/D < r1/CK"), "");
}

// Neither way through a multiplexer passes anything, one because of its select.
TEST(Coverage, Condition)
{
    Coverage f("chosen", R"(
module chosen (clk, a, b, s, q);
  input clk, a, b, s;
  output q;
  wire n;
  MUX2_X1 m (.I0(a), .I1(b), .S(s), .Z(n));
  DFF_X1 r (.D(n), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports {a b s}]", "set_case_analysis 1 [get_ports s]"});
    EXPECT_EQ(f.why("setup r/D < r/CK"), "");
    f.sdc({"set_disable_timing [get_cells m] -from I1 -to Z"});
    EXPECT_EQ(f.why("setup r/D < r/CK"), "condition t.sdc:1 set_case_analysis on s");
}

TEST(Coverage, Loop)
{
    Coverage f("ring", R"(
module ring (clk, q);
  input clk;
  output q;
  wire a, b;
  INV_X1 i1 (.A(b), .Z(a));
  INV_X1 i2 (.A(a), .Z(b));
  DFF_X1 r (.D(b), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_TRUE(f.why("setup r/D < r/CK").starts_with("loop - i")) << f.why("setup r/D < r/CK");
}

TEST(Coverage, ClockGates)
{
    Coverage f("gated");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    Never all = f.never();
    EXPECT_EQ(all.at("gate_setup icg/E < icg/CK"), "no_delay - en");
    EXPECT_EQ(all.at("gate_hold gate/B < gate/A"), "no_delay - en2");
    f.sdc({"set_input_delay 0.1 -clock clk [get_ports {en en2 d}]", "set_output_delay 0 -clock clk [get_ports {out1 out2}]"});
    EXPECT_EQ(f.never(), Never{});
    f.sdc({"set_case_analysis 0 [get_ports en2]"});
    EXPECT_EQ(f.why("setup r3/D < r3/CK"), "constant t.sdc:1 set_case_analysis on en2");
}

// A cell that gates a clock without saying at which level.
TEST(Coverage, GateUnclear)
{
    Coverage f("xored", R"(
module xored (clk, en, d, q);
  input clk, en, d;
  output q;
  wire ck;
  XOR2_X1 x (.A(clk), .B(en), .Z(ck));
  DFF_X1 r (.D(d), .CK(ck), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports {en d}]"});
    EXPECT_EQ(f.why("gate_setup x/B < x/A"), "gate_unclear - x/B");
    f.sdc({"set_clock_gating_check -high [get_cells x]"});
    EXPECT_EQ(f.why("gate_setup x/B < x/A"), "");
}

TEST(Coverage, DataChecks)
{
    Reg2reg f;
    f.sdc({"set_data_check -from [get_pins g1/A] -to [get_pins g1/B] -setup 0.1"});
    EXPECT_EQ(f.numbers("data_setup"), "1 1 0");
    EXPECT_EQ(f.numbers("data_hold"), "");
    f.sdc({"set_case_analysis 0 [get_pins r1/Q]"});
    EXPECT_EQ(f.why("data_setup g1/B < g1/A"), "constant t.sdc:1 set_case_analysis on r1/Q");
}

TEST(Coverage, Pulses)
{
    Reg2reg f;
    f.sdc({"set_min_pulse_width 0.1 [get_pins r2/CK]"});
    EXPECT_EQ(f.why("pulse_high r2/CK"), "");
    EXPECT_NE(f.numbers("pulse_high"), "");
    f.sdc({"set_min_pulse_width -low 0.1 [get_pins g1/A]"});
    EXPECT_EQ(f.why("pulse_low g1/A"), "no_clock - r1/Q") << "a clock doesn't go through a register";
    f.sdc({"set_case_analysis 0 [get_ports clk]"});
    EXPECT_EQ(f.why("pulse_high r2/CK"), "constant t.sdc:1 set_case_analysis on clk");
}

// A pulse made by two ways of different lengths, with an ideal clock: nobody knows how long it is.
TEST(Coverage, PulseUnknown)
{
    Coverage f("shaper", R"(
module shaper (clk, d, q);
  input clk, d;
  output q;
  wire n, k;
  INV_X1 i (.A(clk), .Z(n));
  XOR2_X1 x (.A(clk), .B(n), .Z(k));
  DFF_X1 r (.D(d), .CK(k), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]", "set_sense -pulse rise_triggered_high_pulse [get_pins x/Z]", "set_min_pulse_width 0.01 [get_pins r/CK]"});
    EXPECT_EQ(f.why("pulse_high r/CK"), "pulse_unknown - -");
    f.sdc({"set_propagated_clock [all_clocks]"});
    EXPECT_EQ(f.why("pulse_high r/CK"), "");
}

// A library's width for a reset counts only where a clock gets there; a clock pin is one that
// others are checked against, also without `clock : true`.
TEST(Coverage, PulsesOfOtherPins)
{
    Coverage f("resets", R"(
module RFF_X1 (CK, D, RN, Q);
  input CK, D, RN;
  output Q;
endmodule
module resets (clk, rst_n, d, q);
  input clk, rst_n, d;
  output q;
  RFF_X1 r (.D(d), .CK(clk), .RN(rst_n), .Q(q));
endmodule
)",
               {R"(library (resets) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (RFF_X1) { ff (IQ, IQN) { clocked_on : "CK"; next_state : "D"; clear : "!RN"; }
    pin (CK) { direction : input; capacitance : 0.0018; min_pulse_width_high : 0.1; min_period : 0.3; }
    pin (RN) { direction : input; capacitance : 0.0018; min_pulse_width_low : 0.1;
      timing () { related_pin : "RN"; timing_type : min_pulse_width; fall_constraint (scalar) { values ("0.1"); } } }
    pin (D) { direction : input; capacitance : 0.0015;
      timing () { related_pin : "CK"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.1"); } fall_constraint (scalar) { values ("0.1"); } } }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CK"; timing_type : rising_edge; timing_sense : non_unate; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.1"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } } }
}
)"});
    const auto pulses = [&]
    {
        Never out;
        for (const auto &[check, why] : f.never({"-kinds", "pulse_high pulse_low period"}))
            out.emplace(check, why.substr(0, why.find(' ')));
        return out;
    };
    EXPECT_EQ(pulses(), (Never{{"pulse_high r/CK", "no_clock"}, {"period r/CK", "no_clock"}}));
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_EQ(pulses(), Never{});
    EXPECT_EQ(f.numbers("pulse_low"), "") << "the reset's isn't there";
    f.sdc({"create_clock -name r -period 1 [get_ports rst_n]"});
    EXPECT_EQ(f.numbers("pulse_low"), "1 1 0");
    f.sdc({"set_case_analysis 0 [get_ports clk]"});
    EXPECT_EQ(pulses(), (Never{{"pulse_high r/CK", "constant"}, {"period r/CK", "constant"}}));
}

TEST(Coverage, AnalysisOff)
{
    Reg2reg f;
    ASSERT_TRUE(f.session.write("setup only").update_sta_scenario(f.scenario, {.hold = false}));
    EXPECT_EQ(f.never({"-kinds", "hold"}), (Never{{"hold r1/D < r1/CK", "analysis_off - -"}, {"hold r2/D < r2/CK", "analysis_off - -"}, {"hold r3/D < r3/CK", "analysis_off - -"}}));
    // Another scenario does hold, but for one that is false there: that is the reason.
    f.second("other");
    for (const char *line : reg2reg_all)
        f.sdc({line});
    f.sdc({"set_false_path -to [get_pins r3/D]"});
    EXPECT_EQ(f.never({"-kinds", "hold"}), (Never{{"hold r3/D < r3/CK", "false_path t.sdc:1 set_false_path to r3/D"}}));
    EXPECT_EQ(f.why("setup r3/D < r3/CK"), "") << "the first scenario times it";
    EXPECT_EQ(f.never({"-scenarios", "other", "-kinds", "setup"}), (Never{{"setup r3/D < r3/CK", "false_path t.sdc:1 set_false_path to r3/D"}}));
}

TEST(Coverage, ReasonsThatDiffer)
{
    Reg2reg f;
    f.sdc({"set_false_path -to [get_pins r3/D]"});
    f.second("test");
    for (const char *line : reg2reg_all)
        f.sdc({line});
    EXPECT_EQ(f.never(), Never{});
    f.sdc({"set_case_analysis 1 [get_pins g2/Z]"});
    const std::string both = "differs - default: false_path (set_false_path to r3/D at t.sdc:1); test: constant (set_case_analysis on g2/Z at t.sdc:1)";
    EXPECT_EQ(f.never(), (Never{{"setup r3/D < r3/CK", both}, {"hold r3/D < r3/CK", both}}));
    EXPECT_EQ(f.never({"-reasons", "constant"}), Never{});
    EXPECT_EQ(f.never({"-reasons", "differs"}).size(), 2u);
    f.undo();
    EXPECT_EQ(f.never(), Never{});
}

// A check that only one mode makes is counted, and only that mode has a reason.
TEST(Coverage, ChecksOfOneMode)
{
    Reg2reg f;
    f.second("test");
    for (const char *line : reg2reg_all)
        f.sdc({line});
    f.sdc({"set_data_check -from [get_pins g1/A] -to [get_pins g1/B] -setup 0.1", "set_false_path -to [get_pins g1/B]"});
    EXPECT_EQ(f.numbers("data_setup"), "1 0 1");
    EXPECT_EQ(f.why("data_setup g1/B < g1/A"), "false_path t.sdc:1 set_false_path to g1/B");
}

TEST(Coverage, PowerStates)
{
    Coverage f("mv");
    upf_lines(f, mv_intent);
    f.sdc({"create_clock -name CLK -period 10 [get_ports clk]", "set_input_delay 0 -clock CLK [get_ports {d iso_en}]", "set_output_delay 0 -clock CLK [get_ports out]"});
    const auto state = [&](const char *name) { ASSERT_TRUE(f.session.write("state").update_sta_mode(f.mode, {.power_state = name})); };
    EXPECT_EQ(f.why("setup u_core/r1/D < u_core/r1/CK"), "");
    EXPECT_NE(f.report().find("Power states that no scenario is in: 6"), std::string::npos) << f.report();
    state("PD_CORE.SLEEP");
    EXPECT_EQ(f.why("setup u_core/r1/D < u_core/r1/CK"), "off t.upf:1 VDD_SW in PD_CORE.SLEEP");
    // The line is that of the power intent now, also when only the line changes.
    const auto line = [&](const char *source)
    {
        auto view = f.session.write("line");
        for (const char *name : {"PD_CORE.SLEEP", "SS_CORE.OFF"})
            ASSERT_TRUE(view.update_upf_power_state(view.root().get_upf_power_state_by_name(name), {.source = source}));
    };
    line("t.upf:1, t.upf:9");
    EXPECT_EQ(f.why("setup u_core/r1/D < u_core/r1/CK"), "off t.upf:1, t.upf:9 VDD_SW in PD_CORE.SLEEP");
    line("t.upf:1");
    EXPECT_EQ(f.why("setup u_core/r1/D < u_core/r1/CK"), "off t.upf:1 VDD_SW in PD_CORE.SLEEP");
    // What comes from there is held by its isolation cell.
    EXPECT_EQ(f.why("setup r_out/D < r_out/CK"), "constant t.upf:1 isolation PD_CORE.iso in PD_CORE.SLEEP");
    const std::string text = f.report();
    const auto core = f.row(text, "PD_CORE"), aon = f.row(text, "PD_AON");
    ASSERT_GE(core.size(), 6u) << text;
    EXPECT_EQ(core[0], core[2]) << "all of them never";
    EXPECT_EQ(core[0], core[4]) << "and always off";
    ASSERT_GE(aon.size(), 6u);
    EXPECT_EQ(aon[4], "0");
    EXPECT_NE(text.find("Power states that no scenario is in: 5"), std::string::npos) << text;
    EXPECT_NE(text.find("\nPD_CORE.RUN "), std::string::npos);
    EXPECT_EQ(text.find("\nSS_CORE.ON "), std::string::npos) << "a part of the others";
    // A second mode with the supply on.
    f.second("run");
    f.sdc({"create_clock -name CLK -period 10 [get_ports clk]", "set_input_delay 0 -clock CLK [get_ports {d iso_en}]", "set_output_delay 0 -clock CLK [get_ports out]"});
    EXPECT_EQ(f.why("setup u_core/r1/D < u_core/r1/CK"), "");
    state("SS_CORE.OFF");
    EXPECT_EQ(f.why("setup u_core/r1/D < u_core/r1/CK"),
              "off t.upf:1 VDD_SW in PD_CORE.SLEEP; VDD_SW in SS_CORE.OFF");
    // A third that is like the first adds nothing; one that has another reason does.
    f.second("again");
    state("PD_CORE.SLEEP");
    EXPECT_EQ(f.why("setup u_core/r1/D < u_core/r1/CK"), "off t.upf:1 VDD_SW in PD_CORE.SLEEP; VDD_SW in SS_CORE.OFF");
    f.second("bare");
    EXPECT_EQ(f.why("setup u_core/r1/D < u_core/r1/CK"),
              "differs - default: off (VDD_SW in PD_CORE.SLEEP at t.upf:1); run: off (VDD_SW in SS_CORE.OFF at t.upf:1); "
              "again: off (VDD_SW in PD_CORE.SLEEP at t.upf:1); bare: no_clock (clk)");
}

TEST(Coverage, Options)
{
    Coverage f("reg2reg");
    f.sdc({reg2reg_all[0]});
    EXPECT_EQ(f.report({"-count", "0"}).find("Causes"), std::string::npos);
    const std::string one = f.report({"-count", "1"});
    EXPECT_NE(one.find("more; -count shows more of them"), std::string::npos) << one;
    EXPECT_EQ(f.refused(sta::report::coverage, {"-kinds", "slow"}), "STA-RPT-001");
    EXPECT_EQ(f.refused(sta::report::coverage, {"-reasons", "none"}), "STA-RPT-001");
    EXPECT_EQ(f.refused(sta::report::coverage, {"-count", "-1"}), "STA-RPT-001");
    EXPECT_EQ(f.refused(sta::report::coverage, {"-scenarios", "nope"}), "STA-SCN-005");
    for (const auto &[check, why] : f.never({"-kinds", "output_setup"}))
        EXPECT_EQ(check, "output_setup out");
}

// A scenario that can't be timed is named and left out; with no other there is nothing to say.
TEST(Coverage, ScenarioThatCantBeTimed)
{
    Reg2reg f;
    f.second("bad");
    ASSERT_TRUE(f.session.write("state").update_sta_mode(f.mode, {.power_state = "NOPE"}));
    const std::string id = f.refused(sta::report::coverage, {"-scenarios", "bad"});
    EXPECT_NE(id, "");
    const std::string text = f.report();
    EXPECT_NE(text.find("Scenario bad can't be timed and isn't counted: [" + id + "]"), std::string::npos) << text;
    EXPECT_EQ(f.never(), Never{});
}

// Every check in the netlist is there once, whatever the constraints.
TEST(Coverage, SameChecksInEveryScenario)
{
    for (const char *design : {"reg2reg", "multiclock", "latchy", "gated"})
    {
        Coverage f(design);
        const auto checks = [&]
        {
            const Slacks &s = f.slacks();
            const le::ext::ReadView view = f.session.read();
            std::set<DesignCheck> out;
            for (const Covered &c : covered(view.root(), s, nullptr))
                if (c.check.kind < CoverKind::gate_setup || c.check.kind == CoverKind::output_setup)
                {
                    EXPECT_TRUE(out.insert(c.check).second);
                }
            return out;
        };
        const auto before = checks();
        EXPECT_FALSE(before.empty());
        for (const char *port : {"clk", "clk_a"})
            if (f.netlist->find_pin(port) != sta::netlist::none)
                f.sdc({(std::string("create_clock -name c -period 1 [get_ports ") + port + "]").c_str()});
        EXPECT_EQ(checks(), before) << design;
    }
}
