// Minimum pulse widths and periods, and sta_clock_pulses (STA-065, plan §5.8.7):
// each clock's pulse by hand from its edges and arrivals, which minimum counts,
// and the report.

#include "path_listing.hpp"

#include "model/analysis.hpp"
#include "report/pulses.hpp"
#include "search/pulses.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;

    // A flip-flop with attributes, and one with timing groups instead: of tables that
    // grow by a tenth of the slew.
    const char *const library = R"(library (pulses) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  slew_lower_threshold_pct_rise : 20; slew_upper_threshold_pct_rise : 80; slew_lower_threshold_pct_fall : 20; slew_upper_threshold_pct_fall : 80;
  lu_table_template (t) { variable_1 : constrained_pin_transition; index_1 ("0, 1"); }
  cell (AFF_X1) { ff (IQ, IQN) { clocked_on : "CK"; next_state : "D"; }
    pin (CK) { direction : input; clock : true; capacitance : 0.0018; min_pulse_width_high : 0.3; min_pulse_width_low : 0.4; min_period : 1.5; }
    pin (D) { direction : input; capacitance : 0.0015; }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CK"; timing_type : rising_edge; timing_sense : non_unate; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.1"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } } }
  cell (TFF_X1) { ff (IQ, IQN) { clocked_on : "CK"; next_state : "D"; }
    pin (CK) { direction : input; clock : true; capacitance : 0.0018;
      timing () { related_pin : "CK"; timing_type : min_pulse_width; rise_constraint (t) { values ("0.2, 0.3"); } fall_constraint (t) { values ("0.25, 0.35"); } }
      timing () { related_pin : "CK"; timing_type : minimum_period; rise_constraint (scalar) { values ("0.8"); } fall_constraint (scalar) { values ("0.9"); } } }
    pin (D) { direction : input; capacitance : 0.0015; }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CK"; timing_type : rising_edge; timing_sense : non_unate; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.1"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } } }
}
)";
    const char *const design = R"(
module AFF_X1 (CK, D, Q);
  input CK, D;
  output Q;
endmodule
module TFF_X1 (CK, D, Q);
  input CK, D;
  output Q;
endmodule
module pulsed (clk, other, d, q, q2);
  input clk, other, d;
  output q, q2;
  wire k, kn, a, b, c;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  INV_X1 c1 (.A(k), .Z(kn));
  AFF_X1 r1 (.D(d), .CK(k), .Q(a));
  TFF_X1 r2 (.D(a), .CK(k), .Q(b));
  AFF_X1 r3 (.D(b), .CK(kn), .Q(c));
  DFF_X1 r4 (.D(c), .CK(k), .Q(q));
  AFF_X1 r5 (.D(d), .CK(other), .Q(q2));
endmodule
)";
    const char *const uneven = "create_clock -name clk -period 4 -waveform {0 1} [get_ports clk]";
    const char *const propagated = "set_propagated_clock [all_clocks]";

    struct Pulses : Paths
    {
        Pulses() : Paths("pulsed", design, {library}) {}
        using Paths::Paths;

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(sta::model::set_option(view, name, value));
        }
        void undo() { ASSERT_TRUE(session.write().undo()); }
        PulseChecks checks(bool passing = true, std::uint8_t kinds = 0b1111)
        {
            const Slacks &s = slacks();
            const le::ext::ReadView view = session.read();
            return check_pulses(view.root(), s, kinds, passing, &engine->executor(), &engine->messages());
        }
        std::optional<PulseCheck> check(const std::string &pin, PulseKind kind)
        {
            const Index p = netlist->find_pin(pin);
            EXPECT_NE(p, sta::netlist::none) << pin;
            for (const PulseCheck &c : checks().checks)
                if (c.pin == p && c.kind == kind)
                    return c;
            return std::nullopt;
        }
        PulseCheck at(const std::string &pin, PulseKind kind)
        {
            const auto c = check(pin, kind);
            EXPECT_TRUE(c) << pin;
            return c.value_or(PulseCheck{});
        }
        double arrival(const char *pin, int mm, int edge, int rf, const char *clock = "clk")
        {
            const auto a = arrivals();
            const auto &n = a->network();
            const int c = n.clock(clock), p = n.point(c, n.graph().vertex(netlist->find_pin(pin), false));
            EXPECT_GE(p, 0) << pin;
            return a->arrival(c, p, mm, edge, rf);
        }
        // A minimum from the constraints and what it is set on.
        void expect_minimum(const char *pin, PulseKind kind, double limit, PulseSource from)
        {
            const PulseCheck c = at(pin, kind);
            expect_near(c.limit, limit * ns);
            EXPECT_EQ(c.source, from);
        }
        sta::Result<std::string> run_report(const std::vector<std::string> &args)
        {
            const le::ext::ReadView view = session.read();
            return sta::report::pulses(*engine, view, args, "2026-01-02 03:04:05");
        }
        std::string report(const std::vector<std::string> &args)
        {
            const auto text = run_report(args);
            EXPECT_TRUE(text) << (text ? "" : text.error().text);
            return text.value_or("");
        }
        std::string refused(const std::vector<std::string> &args)
        {
            const auto text = run_report(args);
            return text ? "" : text.error().id;
        }
    };
}

// The clock's own edges, and which of them start a pulse behind an inverter.
TEST(Pulses, IdealClock)
{
    Pulses f;
    f.sdc({uneven});
    expect_near(f.at("r1/CK", PulseKind::high).actual(), 1 * ns);
    expect_near(f.at("r1/CK", PulseKind::low).actual(), 3 * ns);
    expect_near(f.at("r1/CK", PulseKind::period).actual(), 4 * ns);
    expect_near(f.at("r3/CK", PulseKind::high).actual(), 3 * ns);
    expect_near(f.at("r3/CK", PulseKind::low).actual(), 1 * ns);
    f.expect_minimum("r1/CK", PulseKind::high, 0.3, PulseSource::library);
    f.expect_minimum("r1/CK", PulseKind::low, 0.4, PulseSource::library);
    f.expect_minimum("r1/CK", PulseKind::period, 1.5, PulseSource::library);
    expect_near(f.at("r1/CK", PulseKind::high).slack(), 0.7 * ns);
    // No minimum at all; and one, but no clock.
    EXPECT_FALSE(f.check("r4/CK", PulseKind::high));
    EXPECT_FALSE(f.check("r5/CK", PulseKind::high));
    const PulseChecks all = f.checks();
    EXPECT_EQ(all.unchecked[f.netlist->find_pin("r5/CK")], 1);
    EXPECT_EQ(std::ranges::count(all.unchecked, 1), 1);
    EXPECT_EQ(all.checked[f.netlist->find_pin("r1/CK")], 0b111);
    expect_near(all.worst[static_cast<std::size_t>(PulseKind::high)], 0.7 * ns);
    // Nothing fails, and only the kinds asked for.
    EXPECT_TRUE(f.checks(false).checks.empty());
    for (const PulseCheck &c : f.checks(true, pulse_bit(PulseKind::low)).checks)
        EXPECT_EQ(c.kind, PulseKind::low);
}

// Of several pulses in a period, the shortest of each kind.
TEST(Pulses, SeveralPulsesInAPeriod)
{
    Pulses f;
    f.sdc({"create_clock -name clk -period 10 -waveform {0 2 5 6} [get_ports clk]"});
    expect_near(f.at("r1/CK", PulseKind::high).actual(), 1 * ns);
    expect_near(f.at("r1/CK", PulseKind::low).actual(), 3 * ns);
    expect_near(f.at("r1/CK", PulseKind::period).actual(), 4 * ns); // falling, 2 to 6
    // Starting late: from the last falling edge into the next period.
    f.sdc({"create_clock -name clk -period 10 -waveform {1 9.5} [get_ports clk]"});
    expect_near(f.at("r1/CK", PulseKind::high).actual(), 8.5 * ns);
    expect_near(f.at("r1/CK", PulseKind::low).actual(), 1.5 * ns);
}

// Late start and early end, with what both share given back.
TEST(Pulses, PropagatedWithCredit)
{
    Pulses f;
    f.sdc({uneven, propagated, "set_timing_derate -late -clock 1.2", "set_timing_derate -early -clock 0.7"});
    for (const char *pin : {"r1/CK", "r3/CK"})
        for (const PulseKind kind : {PulseKind::high, PulseKind::low})
        {
            SCOPED_TRACE(pin);
            // The clock's edge that makes the transition at the pin.
            const int swaps = std::string(pin) == "r3/CK", open = kind == PulseKind::high ? rise : fall;
            const int from = swaps ? 1 - open : open;
            const double ideal = from == rise ? 1 * ns : 3 * ns;
            const double starts = f.arrival(pin, late, from, open), ends = f.arrival(pin, early, 1 - from, 1 - open);
            const double spread = std::min(starts - f.arrival(pin, early, from, open), f.arrival(pin, late, 1 - from, 1 - open) - ends);
            EXPECT_GT(spread, 0);
            f.option("shared_clock_credit", "true");
            const PulseCheck with = f.at(pin, kind);
            expect_near(with.credit, spread);
            expect_near(with.actual(), ideal + ends - starts + spread);
            f.option("shared_clock_credit", "false");
            const PulseCheck without = f.at(pin, kind);
            EXPECT_EQ(without.credit, 0);
            expect_near(without.actual(), ideal + ends - starts);
            expect_near(f.at(pin, PulseKind::period).actual(), 4 * ns);
        }
}

// The credit doesn't depend on shared_clock_credit_edges: a pulse's two edges never are alike.
TEST(Pulses, CreditInBothModes)
{
    Pulses f;
    f.sdc({uneven, propagated, "set_timing_derate -late -clock 1.2", "set_timing_derate -early -clock 0.7"});
    f.option("shared_clock_credit", "true");
    f.option("shared_clock_credit_edges", "same");
    const double same = f.at("r1/CK", PulseKind::high).credit;
    f.option("shared_clock_credit_edges", "either");
    EXPECT_GT(same, 0);
    EXPECT_EQ(f.at("r1/CK", PulseKind::high).credit, same);
}

// An ideal network's latencies: only their difference between the edges is real.
TEST(Pulses, IdealLatency)
{
    Pulses f;
    f.sdc({uneven, "set_clock_latency -rise 0.5 clk", "set_clock_latency -fall 0.2 clk"});
    expect_near(f.at("r1/CK", PulseKind::high).actual(), 0.7 * ns);
    expect_near(f.at("r1/CK", PulseKind::low).actual(), 3.3 * ns);
    f.sdc({"set_clock_latency -max -rise 0.6 clk", "set_clock_latency -max -fall 0.5 clk"});
    f.option("shared_clock_credit", "true");
    PulseCheck c = f.at("r1/CK", PulseKind::high);
    expect_near(c.credit, 0.1 * ns);
    expect_near(c.actual(), (1 + 0.2 - 0.6 + 0.1) * ns);
    f.option("shared_clock_credit", "false");
    expect_near(f.at("r1/CK", PulseKind::high).actual(), (1 + 0.2 - 0.6) * ns);
}

TEST(Pulses, Jitter)
{
    Pulses f;
    f.sdc({uneven, "set_clock_uncertainty 0.4 clk", "set_clock_jitter -clock clk -cycle 0.05"});
    expect_near(f.at("r1/CK", PulseKind::high).actual(), 1 * ns);
    expect_near(f.at("r1/CK", PulseKind::period).actual(), 3.95 * ns);
    f.sdc({"set_clock_jitter -clock clk -duty_cycle 0.03"});
    expect_near(f.at("r1/CK", PulseKind::high).actual(), 0.97 * ns);
    expect_near(f.at("r1/CK", PulseKind::low).actual(), 2.97 * ns);
    expect_near(f.at("r1/CK", PulseKind::period).actual(), 3.95 * ns);
}

// Timing groups: from tables, by the pin's transition; disabled ones don't count.
TEST(Pulses, TimingGroups)
{
    Pulses f;
    f.sdc({uneven, propagated});
    const auto slew = [&](int rf)
    {
        const auto a = f.arrivals();
        return a->delays_ptr()->slew(a->network().graph().vertex(f.netlist->find_pin("r2/CK"), false), late, rf) * 0.6; // between 20 and 80 %
    };
    EXPECT_GT(slew(rise), 0);
    EXPECT_NEAR(f.at("r2/CK", PulseKind::high).limit, 0.2 * ns + 0.1 * slew(rise), 1e-15);
    EXPECT_NEAR(f.at("r2/CK", PulseKind::low).limit, 0.25 * ns + 0.1 * slew(fall), 1e-15);
    expect_near(f.at("r2/CK", PulseKind::period).limit, 0.9 * ns);
}

// The longest counts, on an object the later command; -high and -low apart.
TEST(Pulses, WhichMinimumCounts)
{
    Pulses f;
    f.sdc({uneven, "set_min_pulse_width 0.2"});
    f.expect_minimum("r4/CK", PulseKind::high, 0.2, PulseSource::design);
    f.expect_minimum("r4/CK", PulseKind::low, 0.2, PulseSource::design);
    EXPECT_FALSE(f.check("r4/CK", PulseKind::period));
    f.expect_minimum("r1/CK", PulseKind::high, 0.3, PulseSource::library);
    // Only where the clock clocks something.
    EXPECT_FALSE(f.check("c0/A", PulseKind::high));
    f.sdc({"set_min_pulse_width -high 0.5 [get_clocks clk]"});
    f.expect_minimum("r1/CK", PulseKind::high, 0.5, PulseSource::clock);
    f.expect_minimum("r1/CK", PulseKind::low, 0.4, PulseSource::library);
    f.sdc({"set_min_pulse_width 0.6 [get_cells r1]"});
    f.expect_minimum("r1/CK", PulseKind::high, 0.6, PulseSource::cell);
    f.expect_minimum("r4/CK", PulseKind::high, 0.5, PulseSource::clock);
    f.sdc({"set_min_pulse_width 1.7 [get_pins r1/CK]", "set_min_pulse_width 1.1 [get_pins c0/A]"});
    f.expect_minimum("r1/CK", PulseKind::high, 1.7, PulseSource::pin);
    f.expect_minimum("c0/A", PulseKind::high, 1.1, PulseSource::pin);
    expect_near(f.at("r1/CK", PulseKind::high).slack(), -0.7 * ns);
    EXPECT_EQ(f.checks(false).checks.size(), 2u);
    // Later on the same pin among others: less, and only for high.
    f.sdc({"set_min_pulse_width -high 0.7 [concat [get_pins r1/CK] [get_pins r2/CK]]"});
    f.expect_minimum("r1/CK", PulseKind::high, 0.7, PulseSource::pin);
    f.expect_minimum("r1/CK", PulseKind::low, 1.7, PulseSource::pin);
    f.undo();
    f.expect_minimum("r1/CK", PulseKind::high, 1.7, PulseSource::pin);
    STA_DELETE(f, min_pulse_width, min_pulse_widths, all_objects);
    f.expect_minimum("r1/CK", PulseKind::high, 0.3, PulseSource::library);
    EXPECT_FALSE(f.check("r4/CK", PulseKind::high));
}

// Objects that get no minimum, or no clock.
TEST(Pulses, LostObjects)
{
    Pulses f("hier");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]"});
    f.checks();
    EXPECT_EQ(f.reported("STA-SRC-011"), 0u);
    f.sdc({"set_min_pulse_width 1.2 [get_cells u_mid1]"});
    EXPECT_TRUE(f.checks().checks.empty());
    EXPECT_EQ(f.reported("STA-SRC-011"), 1u);
    // A pin the clock doesn't get to.
    f.sdc({"set_min_pulse_width 0.1 [get_pins u_mid1/u_leaf/u_ff/D]"});
    EXPECT_EQ(f.checks().unchecked[f.netlist->find_pin("u_mid1/u_leaf/u_ff/D")], 1);
}

// The clock with the least slack, each with its own minimum.
TEST(Pulses, SeveralClocks)
{
    Pulses f;
    f.sdc({uneven, "create_clock -name fast -period 2 -add [get_ports clk]", "set_min_pulse_width 1.05 fast"});
    // clk: 1 against 0.3; fast: 1 against 1.05.
    const PulseCheck c = f.at("r1/CK", PulseKind::high);
    EXPECT_EQ(f.network()->clocks()[static_cast<std::size_t>(c.clock)].name, "fast");
    expect_near(c.slack(), -0.05 * ns);
    expect_near(f.at("r1/CK", PulseKind::period).actual(), 2 * ns);
    f.sdc({"set_min_pulse_width -high 1.4 clk"});
    EXPECT_EQ(f.network()->clocks()[static_cast<std::size_t>(f.at("r1/CK", PulseKind::high).clock)].name, "clk");
}

// A divided clock's own edges, both from its master's rising one.
TEST(Pulses, GeneratedClock)
{
    Pulses f("multiclock");
    f.sdc({"create_clock -name clk -period 4 -waveform {0 1} [get_ports clk_a]", "create_generated_clock -name half -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]", propagated,
           "set_case_analysis 1 [get_ports sel]", "set_min_pulse_width 0.1 [get_pins rm/CK]"});
    const PulseCheck c = f.at("rm/CK", PulseKind::high);
    expect_near(c.ideal, 4 * ns);
    expect_near(c.actual(), 4 * ns + f.arrival("rm/CK", early, fall, fall, "half") - f.arrival("rm/CK", late, rise, rise, "half") + c.credit);
}

// A generated clock whose edges don't work out has no period either, whatever it
// was stored with.
TEST(Pulses, ClockWithoutEdges)
{
    Pulses f;
    f.sdc({"create_clock -name clk -period 10 -waveform {1 5} [get_ports clk]", "create_generated_clock -name g -source [get_ports clk] -edges {1 2 3} -edge_shift {0 0 0} [get_pins c0/Z]"});
    expect_near(f.at("r1/CK", PulseKind::period).actual(), 10 * ns);
    f.sdc({"create_generated_clock -name g -source [get_ports clk] -edges {1 2 3} -edge_shift {0 -3 0} [get_pins c0/Z]"});
    f.sdc({"create_clock -name clk -period 10 -waveform {1 3} [get_ports clk]"});
    EXPECT_FALSE(f.check("r1/CK", PulseKind::period));
    EXPECT_FALSE(f.check("r1/CK", PulseKind::high));
    EXPECT_EQ(f.checks().unchecked[f.netlist->find_pin("r1/CK")], 1);
    EXPECT_GE(f.reported("STA-SRC-008"), 1u);
}

// A pulse generator makes both transitions from one edge: its delays are the width.
TEST(Pulses, PulseGenerator)
{
    Pulses f("shaper", R"(
module shaper (clk, d, q);
  input clk, d;
  output q;
  wire n, k;
  INV_X1 i (.A(clk), .Z(n));
  XOR2_X1 x (.A(clk), .B(n), .Z(k));
  DFF_X1 r (.D(d), .CK(k), .Q(q));
endmodule
)");
    f.sdc({uneven, "set_sense -pulse rise_triggered_high_pulse [get_pins x/Z]", "set_min_pulse_width 0.01 [get_pins r/CK]"});
    // Without delays nobody knows.
    EXPECT_FALSE(f.check("r/CK", PulseKind::high));
    EXPECT_EQ(f.checks().unchecked[f.netlist->find_pin("r/CK")], 1);
    f.sdc({propagated, "set_clock_jitter -clock clk -cycle 0.05 -duty_cycle 0.03"});
    const double up = f.arrival("r/CK", late, rise, rise), down = f.arrival("r/CK", early, rise, fall);
    EXPECT_EQ(f.checks().unchecked[f.netlist->find_pin("r/CK")], 0);
    const PulseCheck high = f.at("r/CK", PulseKind::high), low = f.at("r/CK", PulseKind::low);
    // Whichever comes first, one is within the edge's delays and the other up to the next.
    if (down > up)
        expect_near(high.actual(), down - up + high.credit);
    else
        expect_near(high.actual(), 3.95 * ns + down - up + high.credit);
    const double falls = f.arrival("r/CK", late, rise, fall), rises = f.arrival("r/CK", early, rise, rise);
    expect_near(low.actual(), (rises > f.arrival("r/CK", early, rise, fall) ? 0 : 3.95 * ns) + rises - falls + low.credit);
    EXPECT_NE(high.ideal, low.ideal);
}

// Edits after a report count in the next one.
TEST(Pulses, FollowsEdits)
{
    Pulses f;
    f.sdc({uneven, propagated});
    const auto high = [&] { return f.at("r1/CK", PulseKind::high).slack(); };
    const double before = high();
    const auto follows = [&](const char *command)
    {
        SCOPED_TRACE(command);
        f.sdc({command});
        EXPECT_NE(high(), before);
        f.undo();
        EXPECT_EQ(high(), before);
    };
    follows("create_clock -name clk -period 4 -waveform {0 2} [get_ports clk]");
    follows("set_min_pulse_width 0.35");
    follows("set_min_pulse_width -high 0.35 clk");
    follows("set_min_pulse_width 0.35 [get_cells r1]");
    follows("set_min_pulse_width 0.35 [get_pins r1/CK]");
    follows("set_clock_jitter -clock clk -duty_cycle 0.03");
    follows("set_input_transition 0.4 [get_ports clk]");
    follows("set_load 0.1 [get_nets k]");
    follows("set_timing_derate -late -clock 1.2");
    follows("set_clock_latency -source -late -rise 0.1 clk");
}

TEST(Pulses, Report)
{
    Pulses f;
    f.sdc({uneven, "set_min_pulse_width 1.7 [get_pins r1/CK]", "set_min_pulse_width 1.2 [get_cells r3]", "set_clock_jitter -clock clk -duty_cycle 0.1"});
    const std::string text = f.report({"-digits", "2"});
    const auto has = [&](const std::string &what) { EXPECT_TRUE(text.contains(what)) << what << " in:\n" << text; };
    has("Not checked: 1 pin with a minimum or a largest skew, where no clock gets or its pulse isn't known.\n");
    has("high: 1 fails\n");
    has("low: 1 fails\n");
    EXPECT_FALSE(text.contains("period: ")) << text;
    std::string words = text; // runs of blanks as one
    words.erase(std::ranges::unique(words, [](char a, char b) { return a == ' ' && b == ' '; }).begin(), words.end());
    EXPECT_TRUE(words.contains("-0.80 0.90 1.70 1.00 0.00 0.00 0.00 0.10 pin clk r1/CK\n")) << words;
    EXPECT_TRUE(words.contains("-0.30 0.90 1.20 1.00 0.00 0.00 0.00 0.10 cell r3 clk r3/CK\n")) << words;
    EXPECT_TRUE(words.contains("\n0 3 2.50 period\n")) << words;

    EXPECT_FALSE(f.report({"-kinds", "low"}).contains("high")) << text;
    EXPECT_TRUE(f.report({"-kinds", "period", "-with_passing", "-count", "1"}).contains("2 more; -count shows more of them")) << text;
    EXPECT_FALSE(f.report({"-count", "0"}).contains("high: ")) << text;
    EXPECT_EQ(f.refused({"-kinds", "wide"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-count", "-1"}), "STA-RPT-001");
    EXPECT_EQ(f.refused({"-scenarios", "nope"}), "STA-SCN-005");
    f.sdc({"set_timing_derate -late -min_pulse_width 1.1"});
    EXPECT_EQ(f.refused({}), "STA-SRC-019");
}

// Each pin's row is of the scenario where it is worst.
TEST(Pulses, WorstScenario)
{
    Pulses f;
    f.sdc({uneven});
    {
        le::ext::WriteView view = f.session.write("scenario");
        const auto mode = sta::model::ensure_mode(view, "slow");
        ASSERT_TRUE(mode);
        f.mode = *mode;
        const le::StaScenarioData base = *view.root().get_sta_scenario(f.scenario);
        ASSERT_TRUE(view.create_sta_scenario(sta::model::default_scenario("slow", *mode, base.corner)));
    }
    f.sdc({"create_clock -name wide -period 9 [get_ports clk]", "set_min_pulse_width -low 4.4 wide"});
    const std::string text = f.report({"-with_passing", "-kinds", "high low"});
    std::string words = text;
    words.erase(std::ranges::unique(words, [](char a, char b) { return a == ' ' && b == ' '; }).begin(), words.end());
    const std::string first = f.session.read().root().get_sta_scenario(f.scenario)->name;
    EXPECT_TRUE(words.contains("library clk " + first + " r1/CK\n")) << words; // high
    EXPECT_TRUE(words.contains("clock wide slow r1/CK\n")) << words;            // low
}

// Two clock pins of a cell that must not switch far apart.
namespace
{
    const char *const skew_library = R"(library (skewed) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (TWO_X1) {
    pin (C1) { direction : input; clock : true; capacitance : 0.002; }
    pin (C2) { direction : input; clock : true; capacitance : 0.002;
      timing () { related_pin : "C1"; timing_type : skew_rising; rise_constraint (scalar) { values ("0.04"); } } }
  }
}
)";
    const char *const skew_design = R"(
module TWO_X1 (C1, C2);
  input C1, C2;
endmodule
module skewed (clk, other);
  input clk, other;
  wire k, k1, k2, kn;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(k1));
  CKBUF_X1 c2 (.A(k1), .Z(k2));
  INV_X1 cn (.A(k), .Z(kn));
  TWO_X1 t (.C1(k), .C2(k2));
  TWO_X1 b (.C1(k2), .C2(k));
  TWO_X1 n (.C1(k), .C2(kn));
  TWO_X1 o (.C1(k), .C2(other));
endmodule
)";
}

TEST(Pulses, Skew)
{
    Pulses f("skewed", skew_design, std::vector<std::string>{skew_library});
    f.sdc({uneven, propagated, "create_clock -name other -period 4 [get_ports other]", "set_timing_derate -late 1.1", "set_timing_derate -early 0.9"});
    f.option("shared_clock_credit", "0");
    const PulseCheck late_one = f.at("t/C2", PulseKind::skew);
    EXPECT_EQ(late_one.from, f.netlist->find_pin("t/C1"));
    expect_near(late_one.actual(), f.arrival("t/C2", late, rise, rise) - f.arrival("t/C1", early, rise, rise));
    expect_near(late_one.slack(), 0.04 * ns - late_one.actual());
    EXPECT_LT(late_one.slack(), 0);
    expect_near(f.checks().worst[static_cast<std::size_t>(PulseKind::skew)], std::min(late_one.slack(), f.at("n/C2", PulseKind::skew).slack()));
    // One that comes first is never too late.
    EXPECT_GT(f.at("b/C2", PulseKind::skew).slack(), 0.04 * ns);
    // Upside down, it rises as the other one falls.
    const PulseCheck inverted = f.at("n/C2", PulseKind::skew);
    expect_near(inverted.ideal, 1 * ns);
    f.sdc({"set_clock_jitter -clock clk -duty_cycle 0.05"});
    expect_near(f.at("n/C2", PulseKind::skew).slack(), inverted.slack() - 0.05 * ns);
    expect_near(f.at("t/C2", PulseKind::skew).slack(), late_one.slack());
    // Between two clocks there is none to compare.
    EXPECT_FALSE(f.check("o/C2", PulseKind::skew));
    EXPECT_EQ(f.checks().unchecked[f.netlist->find_pin("o/C2")], 1);
    // What the buffer both ways go through differs by is given back.
    f.option("shared_clock_credit", "1");
    const double shared = f.arrival("c0/Z", late, rise, rise) - f.arrival("c0/Z", early, rise, rise);
    expect_near(f.at("t/C2", PulseKind::skew).credit, shared);
    expect_near(f.at("t/C2", PulseKind::skew).slack(), late_one.slack() + shared);
    // The clock's delay to one of them, and back.
    const double base = f.at("t/C2", PulseKind::skew).slack();
    f.sdc({"set_load 0.05 [get_nets k1]"});
    EXPECT_LT(f.at("t/C2", PulseKind::skew).slack(), base);
    f.undo();
    expect_near(f.at("t/C2", PulseKind::skew).slack(), base);
    // With statistical timing it is taken as large as it may come: what the buffer
    // both ways go through varies by isn't in it.
    f.option("statistical_timing", "1");
    f.vary(0.1);
    const PulseCheck varied = f.at("t/C2", PulseKind::skew);
    const auto clocks = f.arrivals();
    const auto variance = [&](const char *pin, int mm)
    { return clocks->spread(0, clocks->network().point(0, vertex(clocks->network(), pin)), mm, rise, rise).variance; };
    const double common = variance("c0/Z", late) + variance("c0/Z", early);
    EXPECT_GT(common, 0);
    expect_near(varied.variation, 3 * std::sqrt(variance("t/C2", late) + variance("t/C1", early) - common));
    expect_near(varied.slack(), base - varied.variation);
    f.option("shared_clock_credit", "0");
    expect_near(f.at("t/C2", PulseKind::skew).variation, 3 * std::sqrt(variance("t/C2", late) + variance("t/C1", early)));
    for (int i = 0; i < 3; ++i)
        f.undo();
    expect_near(f.at("t/C2", PulseKind::skew).slack(), base);
    std::string words = f.report({"-kinds", "skew"});
    words.erase(std::ranges::unique(words, [](char a, char b) { return a == ' ' && b == ' '; }).begin(), words.end());
    EXPECT_TRUE(words.contains("Slack Actual Maximum Ideal")) << words;
    EXPECT_TRUE(words.contains("skew: 2 fail\n")) << words;
    EXPECT_TRUE(words.contains(" t/C1 clk t/C2\n")) << words;
    // Of several pulses the longest counts, for it is a maximum.
    f.sdc({"create_clock -name clk -period 5 -waveform {0 1 2 2.5} [get_ports clk]"});
    expect_near(f.at("n/C2", PulseKind::skew).ideal, 1 * ns);
    // Nothing of it is missing from the slack.
    EXPECT_EQ(f.reported("STA-SRC-022"), 0u);
}
