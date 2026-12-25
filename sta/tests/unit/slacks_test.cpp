// Checks, required times and slack (STA-062, plan §5.8.4): hand values for
// Liberty checks and output delays, clock relations, uncertainty, jitter and
// clock groups, required times back through the design, path groups, what
// refuses to give a slack, serial == parallel, and everything a kept result
// follows. Expected values come from the synthetic library's closed forms.

#include "search_fixture.hpp"

#include "model/analysis.hpp"
#include "search/slacks.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{
    using namespace sta::test;

    struct Timed : Clocks
    {
        using Clocks::Clocks;

        std::shared_ptr<const Slacks> slacks()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->slacks(view, scenario);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return result ? *result : nullptr;
        }

        // The id and text of the error; empty for none.
        std::string refused()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->slacks(view, scenario);
            return result ? "" : result.error().id + " " + result.error().text;
        }

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(sta::model::set_option(view, name, value));
        }
        void undo() { ASSERT_TRUE(session.write().undo()); }

        // The text of the last message with an id (fixtures have no sink).
        std::string message(std::string_view id)
        {
            std::string out;
            for (const std::string &line : engine->messages().take_output())
                if (line.contains(id))
                    out = line;
            return out;
        }
    };

    sta::graph::VertexId load(const Slacks &s, std::string_view pin)
    {
        const auto &graph = s.arrivals().graph();
        const Index p = graph.netlist().find_pin(pin);
        EXPECT_NE(p, sta::netlist::none) << pin;
        return graph.vertex(p, false);
    }

    std::vector<Check> checks(const Slacks &s, std::string_view pin)
    {
        std::vector<Check> out;
        s.for_each_check(load(s, pin), [&](const Check &c) { out.push_back(c); });
        return out;
    }

    // The worst check at a pin, or one with slack infinity.
    Check worst(const Slacks &s, std::string_view pin, int mm)
    {
        Check out{.mm = mm, .required = mm == late ? std::numeric_limits<double>::infinity() : -std::numeric_limits<double>::infinity()};
        for (const Check &c : checks(s, pin))
            if (c.mm == mm && c.slack() < out.slack())
                out = c;
        return out;
    }

    constexpr double none = std::numeric_limits<double>::infinity();
    double slack(const Slacks &s, std::string_view pin, int mm) { return worst(s, pin, mm).slack(); }

    // d -> r1 -> inverter -> r2 -> q.
    const char *const stage = R"(
module stage (clk, d, q);
  input clk, d;
  output q;
  wire a, b;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  INV_X1 u (.A(a), .Z(b));
  DFF_X1 r2 (.D(b), .CK(clk), .Q(q));
endmodule
)";
    // The same between two clocks.
    const char *const crossing = R"(
module crossing (ca, cb, d, q);
  input ca, cb, d;
  output q;
  wire a, b;
  DFF_X1 r1 (.D(d), .CK(ca), .Q(a));
  INV_X1 u (.A(a), .Z(b));
  DFF_X1 r2 (.D(b), .CK(cb), .Q(q));
endmodule
)";
    const char *const clock5 = "create_clock -name clk -period 5 [get_ports clk]";

    // A constraint table: a + b·clock slew + c·data slew (ns).
    struct Constraint
    {
        double a, b, c;
        double operator()(double clock, double data) const { return (a + b * clock / ns + c * data / ns) * ns; }
    };
    const Constraint setup_r{0.04, 0.1, 0.2}, setup_f{0.045, 0.12, 0.18}, hold_r{-0.01, 0.1, 0.2}, hold_f{-0.005, 0.12, 0.18};
    const Linear dff_rise_t{0.012, 0.05, 4.2}, dff_fall_t{0.01, 0.05, 3.2}, inv_rise_t{0.012, 0.105, 4.2}, inv_fall_t{0.01, 0.085, 3.2};
    constexpr double flop_d = 0.0015 * pf;

    // r2/D after the clock at r1/CK, and its slew, in `stage`.
    struct AtD
    {
        double delay[2], slew[2];
    };
    AtD stage_data(double clock_slew)
    {
        const double af = dff_fall_t(clock_slew, inv_cap), ar = dff_rise_t(clock_slew, inv_cap);
        return {{dff_fall(clock_slew, inv_cap) + inv_rise(af, flop_d), dff_rise(clock_slew, inv_cap) + inv_fall(ar, flop_d)},
                {inv_rise_t(af, flop_d), inv_fall_t(ar, flop_d)}};
    }
}

TEST(Slacks, RegisterToRegister)
{
    Timed f("stage", stage);
    // 10-90 % of 0.1 is 0.075 between the library's 20 and 80 %.
    f.sdc({clock5, "set_clock_latency -source -early 0.1 clk", "set_clock_latency -source -late 0.3 clk", "set_clock_latency 0.5 clk",
           "set_clock_transition 0.1 clk"});
    const auto s = f.slacks();
    ASSERT_TRUE(s);
    const double ck = 0.075 * ns;
    const AtD d = stage_data(ck);
    const auto found = checks(*s, "r2/D");
    ASSERT_EQ(found.size(), 4u); // setup and hold, rising and falling
    for (const Check &c : found)
    {
        const bool setup = c.kind == CheckKind::setup;
        EXPECT_EQ(c.mm, setup ? late : early);
        EXPECT_EQ(c.clock_rf, rise);
        EXPECT_EQ(c.group, 0);
        const Constraint &table = setup ? (c.rf == rise ? setup_r : setup_f) : c.rf == rise ? hold_r : hold_f;
        expect_near(c.value, table(ck, d.slew[c.rf]));
        expect_near(c.relation, setup ? 5 * ns : 0);
        // The clock comes early to the capturing flop and late to the launching
        // one for setup, the other way round for hold.
        expect_near(c.clock_arrival, setup ? 0.6 * ns : 0.8 * ns);
        expect_near(c.arrival, (setup ? 0.8 : 0.6) * ns + d.delay[c.rf]);
        expect_near(c.required, setup ? 5.6 * ns - c.value : 0.8 * ns + c.value);
        expect_near(c.slack(), setup ? 4.8 * ns - d.delay[c.rf] - c.value : d.delay[c.rf] - 0.2 * ns - c.value);
        // The arrival and required time kept for the pin.
        const auto here = s->arrivals().at(c.endpoint);
        ASSERT_EQ(here.size(), 1u);
        expect_near(here[0].v[c.mm][c.rf], c.arrival);
        expect_near(s->required(c.endpoint, 0, c.mm, c.rf), c.required);
        expect_near(s->slack(c.endpoint, c.mm, c.rf), c.slack());
    }
    // Nothing arrives at d: no check there.
    EXPECT_TRUE(checks(*s, "r1/D").empty());
    EXPECT_TRUE(std::isnan(s->slack(load(*s, "r1/D"), late)));
}

TEST(Slacks, RecoveryAndRemoval)
{
    Timed f("reg2reg");
    f.sdc({clock5, "set_input_delay 0.2 -clock clk [get_ports rst_n]"});
    const auto s = f.slacks();
    std::size_t seen = 0;
    for (const Check &c : checks(*s, "r1/RN"))
    {
        ++seen;
        EXPECT_EQ(s->group_name(c.group), "auto_async");
        if (c.kind == CheckKind::recovery)
            expect_near(c.slack(), 4.8 * ns - (c.rf == rise ? 0.03 : 0.035) * ns);
        else
        {
            EXPECT_EQ(c.kind, CheckKind::removal);
            expect_near(c.slack(), 0.2 * ns - (c.rf == rise ? 0.02 : 0.025) * ns);
        }
    }
    EXPECT_EQ(seen, 4u);
    // r3's data is in the clock's group.
    EXPECT_EQ(s->group_name(worst(*s, "r3/D", late).group), "clk");
}

TEST(Slacks, OutputDelays)
{
    Timed f("stage", stage);
    f.sdc({clock5, "set_clock_latency -source -early 0.1 clk", "set_clock_latency -source -late 0.3 clk", "set_clock_latency 0.5 clk",
           "set_output_delay -max 1 -clock clk [get_ports q]", "set_output_delay -min -0.4 -clock clk [get_ports q]"});
    const double q = dff_rise(0, 0), qf = dff_fall(0, 0);
    auto s = f.slacks();
    EXPECT_EQ(worst(*s, "q", late).kind, CheckKind::output);
    EXPECT_EQ(worst(*s, "q", late).clock_vertex, sta::graph::none);
    // Setup: the edge 5 later, early at 0.6, 1 needed outside; launched at 0.8.
    expect_near(slack(*s, "q", late), 5.6 * ns - 1 * ns - (0.8 * ns + q));
    // Hold: 0.4 needed after the late edge.
    expect_near(slack(*s, "q", early), 0.6 * ns + qf - (0.8 * ns + 0.4 * ns));

    // Latencies left out, one after the other.
    f.sdc({"set_output_delay 1 -clock clk -source_latency_included [get_ports q]"});
    expect_near(worst(*f.slacks(), "q", late).clock_arrival, 0.5 * ns);
    f.sdc({"set_output_delay 1 -clock clk -network_latency_included [get_ports q]"});
    expect_near(worst(*f.slacks(), "q", late).clock_arrival, 0.1 * ns);
    expect_near(worst(*f.slacks(), "q", early).clock_arrival, 0.3 * ns);
    // The clock at a pin; the falling edge.
    f.sdc({"set_output_delay 1 -clock clk -reference_pin [get_pins r2/CK] [get_ports q]"});
    expect_near(worst(*f.slacks(), "q", late).clock_arrival, 0.6 * ns);
    f.sdc({"set_output_delay 1 -clock clk -clock_fall [get_ports q]"});
    s = f.slacks();
    expect_near(worst(*s, "q", late).relation, 2.5 * ns);
    expect_near(worst(*s, "q", early).relation, -2.5 * ns);
    EXPECT_EQ(worst(*s, "q", late).clock_edge, fall);

    // Only the cases given are checked, and the worst of several counts.
    STA_DELETE(f, io_delay, io_delays, on("q"));
    f.sdc({"set_output_delay -max -rise 1 -clock clk [get_ports q]"});
    s = f.slacks();
    ASSERT_EQ(checks(*s, "q").size(), 1u);
    EXPECT_EQ(checks(*s, "q")[0].rf, rise);
    f.sdc({"create_clock -name w -period 2.5", "set_output_delay 0.5 -clock w -add_delay [get_ports q]"});
    s = f.slacks();
    // 2.5 - 0.5 against w (which has no latency), 5.6 - 1 against clk.
    EXPECT_EQ(s->group_name(worst(*s, "q", late).group), "w");
    expect_near(slack(*s, "q", late), 2 * ns - (0.8 * ns + q));
}

TEST(Slacks, OutputDelaysInsideAndFromInputs)
{
    // Input to output against a virtual clock; and an output delay on a pin
    // inside, whose path still goes on.
    Timed f("chain");
    f.sdc({"create_clock -name v -period 10", "set_input_delay 1 -clock v [get_ports in]", "set_output_delay 2 -clock v [get_ports out]"});
    const double through = slack(*f.slacks(), "out", late);
    EXPECT_GT(through, 6 * ns);
    EXPECT_LT(through, 7 * ns);
    f.sdc({"set_output_delay 9.5 -clock v [get_pins u2/A]"});
    const auto s = f.slacks();
    EXPECT_LT(slack(*s, "u2/A", late), 0);
    expect_near(slack(*s, "out", late), through);
    // The input is on both paths: the tighter counts there.
    expect_near(s->slack(vertex(s->arrivals().clocks().network(), "in"), late), slack(*s, "u2/A", late));
    EXPECT_EQ(s->summary(late).violations, 1u);
}

TEST(Slacks, OutputDelaysThatCantBeTimed)
{
    Timed f("stage", stage);
    f.sdc({clock5, "create_clock -name w -period 3", "set_output_delay 1 -clock w [get_ports q]"});
    {
        le::ext::WriteView view = f.session.write("delete");
        for (const auto id : view.root().get_sta_mode_clocks(f.mode))
        {
            if (view.root().get_sta_clock(id)->name == "w")
            {
                ASSERT_TRUE(view.delete_sta_clock(id));
                break;
            }
        }
    }
    EXPECT_TRUE(f.refused().starts_with("STA-SRC-014 the output delay on q")) << f.refused();
    f.undo();
    EXPECT_EQ(f.refused(), "");
    f.sdc({"set_output_delay 1 -clock w -reference_pin [get_pins r2/CK] [get_ports q]"});
    EXPECT_TRUE(f.refused().starts_with("STA-SRC-015")) << f.refused();
    // Without a clock there is nothing to check against: said, not dropped.
    f.sdc({"set_output_delay 1 [get_ports q]"});
    const auto s = f.slacks();
    EXPECT_TRUE(checks(*s, "q").empty());
    EXPECT_TRUE(f.message("STA-SRC-022").contains("output delays without a clock (1)"));
}

TEST(Slacks, BetweenClocks)
{
    Timed f("crossing", crossing);
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 4 [get_ports cb]"});
    auto s = f.slacks();
    // 10 and 4 meet every 20: launched at 10, caught at 12.
    Check c = worst(*s, "r2/D", late);
    expect_near(c.relation, 2 * ns);
    expect_near(c.launch_edge, 10 * ns);
    expect_near(worst(*s, "r2/D", early).relation, 0);
    EXPECT_EQ(s->group_name(c.group), "b");
    // Caught by a flop on the falling edge, through an inverter.
    f.sdc({"create_clock -name b -period 10 -waveform {3 9} [get_ports cb]"});
    s = f.slacks();
    expect_near(worst(*s, "r2/D", late).relation, 3 * ns);
    expect_near(worst(*s, "r2/D", early).relation, -7 * ns);
}

TEST(Slacks, CapturedByAFallingEdge)
{
    Timed f("inverted", R"(
module inverted (clk, d, q);
  input clk, d;
  output q;
  wire a, n;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  INV_X1 c (.A(clk), .Z(n));
  DFF_X1 r2 (.D(a), .CK(n), .Q(q));
endmodule
)");
    f.sdc({clock5, "set_propagated_clock clk"});
    const auto s = f.slacks();
    const Check c = worst(*s, "r2/D", late);
    EXPECT_EQ(c.clock_edge, fall);
    EXPECT_EQ(c.clock_rf, rise);
    expect_near(c.relation, 2.5 * ns);
    expect_near(c.clock_arrival, inv_rise(0, ck_cap));
}

TEST(Slacks, ClockUsedAsData)
{
    Timed f("asdata", R"(
module asdata (clk, q);
  input clk;
  output q;
  DFF_X1 r (.D(clk), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({clock5});
    const auto s = f.slacks();
    // Rising at 0 it is caught 5 later; falling at 2.5, 2.5 later.
    double relation[2] = {};
    for (const Check &c : checks(*s, "r/D"))
        if (c.mm == late)
        {
            EXPECT_TRUE(Arrivals::tag(c.launch).clock_as_data);
            relation[c.rf] = c.relation;
        }
    expect_near(relation[rise], 5 * ns);
    expect_near(relation[fall], 2.5 * ns);
}

TEST(Slacks, TooManyEdgesToExpand)
{
    Timed f("crossing", crossing);
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 3.337 [get_ports cb]"});
    auto s = f.slacks();
    expect_near(worst(*s, "r2/D", late).relation, 3.337 * ns);
    EXPECT_TRUE(f.message("STA-SRC-021").contains("a and b"));
    // With the limit up they expand; every offset of the two comes up.
    f.option("clock_lcm_limit", "20000");
    expect_near(worst(*f.slacks(), "r2/D", late).relation, 0.001 * ns);
    EXPECT_EQ(f.message("STA-SRC-021"), "");
}

TEST(Slacks, Uncertainty)
{
    Timed f("crossing", crossing);
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 10 [get_ports cb]", "set_clock_uncertainty 0.1 b",
           "set_clock_uncertainty 5 a"});
    auto at = [&](int mm) { return worst(*f.slacks(), "r2/D", mm).uncertainty; };
    const double before = slack(*f.slacks(), "r2/D", late);
    // The capturing clock's; for setup and hold.
    expect_near(at(late), 0.1 * ns);
    expect_near(at(early), 0.1 * ns);
    const double hold = slack(*f.slacks(), "r2/D", early);
    f.sdc({"set_clock_uncertainty -setup 0.2 b"});
    expect_near(at(late), 0.2 * ns);
    expect_near(at(early), 0.1 * ns);
    expect_near(slack(*f.slacks(), "r2/D", late), before - 0.1 * ns);
    f.sdc({"set_clock_uncertainty -hold 0.3 b"});
    expect_near(slack(*f.slacks(), "r2/D", early), hold - 0.2 * ns);
    // The other edge's doesn't count.
    f.sdc({"set_clock_uncertainty -fall 0.9 b"});
    expect_near(at(late), 0.2 * ns);
    // On a pin: from there on, over the clock's, even when smaller.
    f.sdc({"set_clock_uncertainty 0.05 [get_ports cb]"});
    expect_near(at(late), 0.05 * ns);
    f.sdc({"set_clock_uncertainty -setup 0.07 [get_pins r2/CK]"});
    expect_near(at(late), 0.07 * ns);
    expect_near(at(early), 0.05 * ns);
    // Between the two clocks: over both.
    f.sdc({"set_clock_uncertainty 0.4 -from b -to a"});
    expect_near(at(late), 0.07 * ns);
    f.sdc({"set_clock_uncertainty 0.4 -from a -to b"});
    expect_near(at(late), 0.4 * ns);
    f.sdc({"set_clock_uncertainty 0.6 -setup -rise_from a -rise_to b"});
    expect_near(at(late), 0.6 * ns);
    expect_near(at(early), 0.4 * ns);
    f.sdc({"set_clock_uncertainty 0.8 -fall_from a -to b", "set_clock_uncertainty 0.8 -from a -fall_to b"});
    expect_near(at(late), 0.6 * ns);
    // The later command counts.
    f.sdc({"set_clock_uncertainty 0.3 -from a -to b"});
    expect_near(at(late), 0.3 * ns);

    // An output delay has no clock pin: the clock's own.
    f.sdc({"set_output_delay 1 -clock b [get_ports q]"});
    expect_near(worst(*f.slacks(), "q", late).uncertainty, 0.2 * ns);

    // Where no clock gets, it does nothing.
    f.sdc({"set_clock_uncertainty 1 [get_ports d]"});
    f.slacks();
    EXPECT_TRUE(f.message("STA-SRC-023").contains("d is ignored"));
}

TEST(Slacks, UncertaintyWhereWaysMeet)
{
    // Two ways to the flop, each with its own: the larger counts.
    Timed f("meet", R"(
module meet (clk, d, q);
  input clk, d;
  output q;
  wire a, b, e;
  BUF_X1 u (.A(clk), .Z(a));
  BUF_X1 v (.A(clk), .Z(b));
  NAND2_X1 n (.A(a), .B(b), .Z(e));
  DFF_X1 r1 (.D(d), .CK(e), .Q(q));
endmodule
)");
    f.sdc({clock5, "set_input_delay 1 -clock clk [get_ports d]", "set_clock_uncertainty 0.3 [get_pins u/Z]", "set_clock_uncertainty 0.2 [get_pins v/Z]"});
    expect_near(worst(*f.slacks(), "r1/D", late).uncertainty, 0.3 * ns);
    f.sdc({"set_clock_uncertainty 0.35 [get_pins v/Z]"});
    expect_near(worst(*f.slacks(), "r1/D", late).uncertainty, 0.35 * ns);
}

TEST(Slacks, Jitter)
{
    Timed f("inverted", R"(
module inverted (clk, c2, d, q, p, o);
  input clk, c2, d;
  output q, p, o;
  wire a, n;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  INV_X1 c (.A(clk), .Z(n));
  DFF_X1 r2 (.D(a), .CK(n), .Q(q));
  DFF_X1 r3 (.D(a), .CK(clk), .Q(p));
  DFF_X1 r4 (.D(a), .CK(c2), .Q(o));
endmodule
)");
    f.sdc({clock5, "create_clock -name c2 -period 5 [get_ports c2]", "set_clock_uncertainty 0.1 clk", "set_clock_jitter -clock clk -cycle 0.02 -duty_cycle 0.03"});
    const auto s = f.slacks();
    // A cycle apart; the same edge, which has none; half a cycle apart; another clock.
    expect_near(worst(*s, "r3/D", late).uncertainty, 0.12 * ns);
    expect_near(worst(*s, "r3/D", early).uncertainty, 0.1 * ns);
    expect_near(worst(*s, "r2/D", late).uncertainty, 0.13 * ns);
    expect_near(worst(*s, "r2/D", early).uncertainty, 0.13 * ns);
    expect_near(worst(*s, "r4/D", late).uncertainty, 0);
}

TEST(Slacks, ClockGroups)
{
    Timed f("crossing", crossing);
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 10 [get_ports cb]", "create_clock -name c -period 10",
           "set_input_delay 1 -clock a [get_ports d]"});
    auto timed = [&] { return slack(*f.slacks(), "r2/D", late) != none; };
    EXPECT_TRUE(timed());
    for (const char *kind : {"-asynchronous", "-logically_exclusive", "-physically_exclusive"})
    {
        f.sdc({std::format("set_clock_groups {} -name g -group a -group b", kind).c_str()});
        EXPECT_FALSE(timed()) << kind;
        EXPECT_NE(slack(*f.slacks(), "r1/D", late), none); // a against itself
        f.undo();
        EXPECT_TRUE(timed());
    }
    // Together, apart from others only, or apart but timed.
    f.sdc({"set_clock_groups -asynchronous -name g -group {a b} -group c"});
    EXPECT_TRUE(timed());
    f.sdc({"set_clock_groups -asynchronous -name g -allow_paths -group a -group b"});
    EXPECT_TRUE(timed());
    // One group is apart from every other clock.
    f.sdc({"set_clock_groups -asynchronous -name g -group b"});
    EXPECT_FALSE(timed());
    f.sdc({"set_clock_groups -asynchronous -name g -group c"});
    EXPECT_TRUE(timed());
    // Text that isn't a list, as an edit of the object can leave: it names no clock.
    {
        le::ext::WriteView view = f.session.write("edit");
        const auto id = view.root().get_sta_mode_clock_groups(f.mode).front();
        if (!view.update_sta_clock_groups(id, {.groups = std::vector<std::string>{"{b"}}))
            view.fail();
    }
    EXPECT_TRUE(timed());
}

TEST(Slacks, RequiredTimes)
{
    // On one path every pin has the endpoint's slack.
    Timed f("stage", stage);
    f.sdc({clock5});
    auto s = f.slacks();
    const auto &network = s->arrivals().clocks().network();
    for (int mm : {early, late})
        for (const char *pin : {"r1/Q", "u/A", "u/Z"})
            expect_near(s->slack(vertex(network, pin), mm), slack(*s, "r2/D", mm));
    // By transition too: the inverter swaps them.
    expect_near(s->slack(vertex(network, "u/A"), late, rise), s->slack(load(*s, "r2/D"), late, fall));

    // An ideal latency on the way is part of the path.
    f.sdc({"set_ideal_network [get_pins u/Z]", "set_ideal_latency 0.3 [get_pins r2/D]"});
    s = f.slacks();
    expect_near(s->slack(vertex(s->arrivals().clocks().network(), "r1/Q"), late), slack(*s, "r2/D", late));
    expect_near(s->slack(vertex(s->arrivals().clocks().network(), "r1/Q"), early), slack(*s, "r2/D", early));
}

TEST(Slacks, RequiredTimesOfEachTag)
{
    // d comes from two clocks' data: each has its own required time.
    Timed f("crossing", crossing);
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 10 -waveform {4 9} [get_ports cb]",
           "set_input_delay 1 -clock a [get_ports d]", "set_input_delay 2 -clock b -add_delay [get_ports d]", "set_input_delay 3 -add_delay [get_ports d]"});
    const auto s = f.slacks();
    const auto v = vertex(s->arrivals().clocks().network(), "d");
    const auto here = s->arrivals().at(v);
    ASSERT_EQ(here.size(), 3u);
    const double setup = setup_r(0, 0);
    EXPECT_EQ(here[0].tag, 0u); // no clock: unconstrained
    EXPECT_TRUE(std::isnan(s->required(v, 0, late, rise)));
    expect_near(s->required(v, 1, late, rise), 10 * ns - setup);
    expect_near(s->required(v, 2, late, rise), 6 * ns - setup);
}

TEST(Slacks, GroupsAndSummary)
{
    Timed f("crossing", crossing);
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 0.1 [get_ports cb]", "set_input_delay 9.99 -clock a [get_ports d]",
           "set_output_delay 1 -clock a [get_ports q]", "set_output_delay 0.05 -clock b -add_delay [get_ports q]"});
    const auto s = f.slacks();
    // r1/D for a; r2/D for b; q for both.
    EXPECT_EQ(s->endpoints().size(), 8u);
    EXPECT_TRUE(std::ranges::is_sorted(s->endpoints(), {}, [](const EndpointSlack &e) { return std::tuple(e.endpoint, e.mm, e.group); }));
    const double r1 = slack(*s, "r1/D", late), r2 = slack(*s, "r2/D", late), q = slack(*s, "q", late);
    EXPECT_LT(r1, 0);
    EXPECT_LT(r2, 0);
    EXPECT_LT(q, 0);
    const SlackSummary all = s->summary(late), a = s->summary(late, 0), b = s->summary(late, 1);
    EXPECT_EQ(all.endpoints, 3u);
    EXPECT_EQ(all.violations, 3u);
    expect_near(all.worst, std::min({r1, r2, q}));
    expect_near(all.total_negative, r1 + r2 + q); // q once, though in two groups
    EXPECT_EQ(a.endpoints, 2u);
    EXPECT_EQ(b.endpoints, 2u);
    EXPECT_LT(b.worst, 0);
    const SlackSummary none_there = s->summary(late, s->async_group());
    EXPECT_EQ(none_there.endpoints, 0u);
    EXPECT_EQ(none_there.worst, none);
    EXPECT_EQ(none_there.total_negative, 0);
    EXPECT_EQ(s->group_name(s->default_group()), "auto_default");
}

TEST(Slacks, ClockGates)
{
    Timed f("gated");
    f.sdc({clock5, "set_input_delay 0.2 -clock clk [get_ports {en en2 d}]"});
    const auto s = f.slacks();
    const Check c = worst(*s, "icg/E", late);
    EXPECT_EQ(s->group_name(c.group), "auto_clock_gating");
    expect_near(c.slack(), 4.8 * ns - 0.035 * ns);
    // The gate made of plain logic has no check yet, and that is said.
    EXPECT_TRUE(f.message("STA-SRC-022").contains("clock gating by plain cells (1)"));
}

// A design saved before STA kept its own groups' names can have a clock or a
// group with one: an error, not two groups with the same name.
TEST(Slacks, AutoGroupNamesInASavedDesign)
{
    const auto unchecked = [](Timed &f, std::vector<const char *> commands)
    {
        auto clocks = std::exchange(le::edit::create_checks<le::StaClockData>(), {});
        auto groups = std::exchange(le::edit::create_checks<le::StaPathGroupData>(), {});
        auto exceptions = std::exchange(le::edit::create_checks<le::StaExceptionData>(), {});
        for (const char *command : commands)
            f.sdc({command});
        le::edit::create_checks<le::StaClockData>() = std::move(clocks);
        le::edit::create_checks<le::StaPathGroupData>() = std::move(groups);
        le::edit::create_checks<le::StaExceptionData>() = std::move(exceptions);
    };
    struct Case
    {
        const char *clock, *group, *taken;
    };
    for (const Case &c : {Case{"clk", "auto_async", "path group auto_async"}, {"auto_default", "mine", "clock auto_default"}, {"clk", "mine", nullptr}})
    {
        Timed f("stage", stage);
        const std::string clock = std::string("create_clock -period 5 [get_ports clk] -name ") + c.clock;
        const std::string group = std::string("group_path -to [get_ports q] -name ") + c.group;
        unchecked(f, {clock.c_str(), "set_output_delay 1 -clock [all_clocks] [get_ports q]", group.c_str()});
        const auto path = std::filesystem::temp_directory_path() / std::format("sta_slacks_{}.led", getpid());
        ASSERT_TRUE(f.session.write().write_db(path.string()));

        le::Session reopened;
        le::StaScenarioId scenario;
        {
            le::ext::WriteView view = reopened.write("reopen");
            const auto read = view.read_db(path.string());
            std::filesystem::remove(path);
            ASSERT_TRUE(read) << read.error();
            const std::vector<std::string> libs{(liberty_data_dir / "sta_tt_0p9v_nldm.lib").string()};
            ASSERT_TRUE(liberty::load_libraries(view, liberty::build_files(libs), libs));
            const le::Root &root = view.root();
            ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_stage"), "stage"))));
            scenario = (*sta::model::ensure_scenarios(view)).front();
        }
        le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
        le::ext::ReadView view = reopened.read();
        const auto after = sta::engine(ctx)->slacks(view, scenario);
        EXPECT_EQ(after.has_value(), !c.taken);
        if (!after && c.taken)
        {
            EXPECT_EQ(after.error().id, "STA-SDC-059");
            EXPECT_TRUE(after.error().text.ends_with(std::string(": ") + c.taken)) << after.error().text;
        }
    }
}

TEST(Slacks, ScenarioAnalyses)
{
    Timed f("stage", stage);
    f.sdc({clock5, "set_output_delay 1 -clock clk [get_ports q]"});
    auto analyses = [&](bool setup, bool hold)
    {
        le::ext::WriteView view = f.session.write("analyses");
        ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.setup = setup, .hold = hold}));
    };
    for (const bool setup : {true, false})
        for (const bool hold : {true, false})
        {
            analyses(setup, hold);
            const auto s = f.slacks();
            for (const char *pin : {"r2/D", "q"})
            {
                EXPECT_EQ(slack(*s, pin, late) != none, setup) << pin;
                EXPECT_EQ(slack(*s, pin, early) != none, hold) << pin;
            }
        }
}

TEST(Slacks, ChecksThatAreOff)
{
    Timed f("stage", stage);
    f.sdc({clock5});
    EXPECT_NE(slack(*f.slacks(), "r2/D", late), none);
    f.sdc({"set_case_analysis 0 [get_pins r2/D]"});
    EXPECT_TRUE(checks(*f.slacks(), "r2/D").empty());
    f.undo();
    f.sdc({"set_disable_timing [get_cells r2]"});
    EXPECT_TRUE(checks(*f.slacks(), "r2/D").empty());
    f.undo();
    // No clock at the capturing flop.
    f.sdc({"set_sense -type clock -stop_propagation [get_pins r2/CK]"});
    EXPECT_TRUE(checks(*f.slacks(), "r2/D").empty());
    EXPECT_TRUE(std::isnan(f.slacks()->slack(load(*f.slacks(), "u/A"), late)));
}

// Constraints STA doesn't apply yet would make the slack wrong: an error, never
// a wrong number.
TEST(Slacks, RefusesWhatItDoesntApply)
{
    Timed f("stage", stage);
    f.sdc({clock5});
    const double base = slack(*f.slacks(), "r2/D", late);
    f.sdc({"set_timing_derate -late -aocvm_guardband 1.1"});
    const std::string text = f.refused();
    EXPECT_TRUE(text.starts_with("STA-SRC-019") && text.contains("set_timing_derate -aocvm_guardband (t.sdc:1)")) << text;
    f.undo();
    expect_near(slack(*f.slacks(), "r2/D", late), base);
    f.engine->messages().take_output();
    f.sdc({"set_min_pulse_width 0.1 clk", "set_data_check -from [get_pins r1/D] -to [get_pins r2/D] -setup 0.1"});
    expect_near(slack(*f.slacks(), "r2/D", late), base);
    const std::string said = f.message("STA-SRC-022");
    EXPECT_TRUE(said.contains("data checks between pins without data from a clock (1)")) << said;
    EXPECT_FALSE(said.contains("set_min_pulse_width")) << said; // sta_clock_pulses checks it
}

TEST(Slacks, Latches)
{
    Timed f("latchy");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]", "set_input_delay 0.2 -clock clk [get_ports d]"});
    const auto s = f.slacks();
    ASSERT_TRUE(s);
    // la is open while clk is low, and closes as it rises: 4 after r0's launch.
    Check c = worst(*s, "la/D", late);
    expect_near(c.relation, 4 * ns);
    EXPECT_EQ(c.clock_rf, fall);
    expect_near(worst(*s, "la/D", early).relation, 0);
    // lb, launched as la opens at 2, closes at 6.
    expect_near(worst(*s, "lb/D", late).relation, 4 * ns);
}

// From a flop to a latch: held up half a cycle by one on the other phase, and for
// one that opens as the flop launches a whole cycle.
TEST(Slacks, LatchAfterAFlop)
{
    auto design = [](const char *name, const char *enable)
    {
        return std::format(R"(
module {} (clk, d, q);
  input clk, d;
  output q;
  wire a, n;
  DFF_X1 r (.D(d), .CK(clk), .Q(a));
  INV_X1 c (.A(clk), .Z(n));
  LATCH_X1 l (.D(a), .G({}), .Q(q));
endmodule
)",
                           name, enable);
    };
    // Two names: Layout Engine reads a path once per process.
    Timed other("other_phase", design("other_phase", "n"));
    other.sdc({clock5, "set_output_delay 1 -clock clk [get_ports q]"});
    const auto s = other.slacks();
    ASSERT_TRUE(s);
    expect_near(worst(*s, "l/D", late).relation, 5 * ns);
    expect_near(worst(*s, "l/D", early).relation, 0);
    // Launched as the latch opens, half a cycle before the output's edge.
    expect_near(worst(*s, "q", late).relation, 2.5 * ns);

    Timed same("same_phase", design("same_phase", "clk"));
    same.sdc({clock5});
    const auto t = same.slacks();
    ASSERT_TRUE(t);
    expect_near(worst(*t, "l/D", late).relation, 7.5 * ns);
    expect_near(worst(*t, "l/D", early).relation, 2.5 * ns);
}

TEST(Slacks, LatchesHeldOpenOrWithoutAClock)
{
    Timed f("held", R"(
module held (clk, en, d, q);
  input clk, en, d;
  output q;
  wire a;
  DFF_X1 r (.D(d), .CK(clk), .Q(a));
  LATCH_X1 l (.D(a), .G(en), .Q(q));
endmodule
)");
    f.sdc({clock5});
    f.engine->messages().take_output();
    f.slacks();
    EXPECT_TRUE(f.message("STA-SRC-022").contains("latches no clock gets to (1)"));
    f.sdc({"set_case_analysis 1 [get_ports en]"});
    EXPECT_EQ(f.refused(), "");
    EXPECT_EQ(f.message("STA-SRC-022"), "");
    f.sdc({"set_case_analysis 0 [get_ports en]"});
    EXPECT_EQ(f.refused(), "");
    EXPECT_EQ(f.message("STA-SRC-022"), "");
}

TEST(Slacks, SameForAnyThreadCount)
{
    std::string ports, outs, body;
    for (int i = 0; i < 300; ++i)
    {
        ports += std::format(", o{}", i);
        outs += std::format("  output o{};\n", i);
        body += std::format("  wire q{0}, n{0};\n  DFF_X1 r{0} (.D(o{0}), .CK({2}), .Q(q{0}));\n  NAND2_X1 g{0} (.A(q{0}), .B({1}), .Z(n{0}));\n"
                            "  XOR2_X1 x{0} (.A(n{0}), .B(d), .Z(o{0}));\n",
                            i, i ? std::format("n{}", i / 2) : "d", i % 3 ? "clk" : "c2");
    }
    Timed f("wide", "module wide (clk, c2, d" + ports + ");\n  input clk, c2, d;\n" + outs + body + "endmodule\n");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "create_clock -name c2 -period 0.75 [get_ports c2]", "set_input_delay 0.1 -clock clk [get_ports d]",
           "set_output_delay 0.2 -clock c2 [all_outputs]", "set_propagated_clock clk", "set_clock_uncertainty 0.02 [all_clocks]"});
    const auto kept = f.slacks();
    ASSERT_TRUE(kept);
    EXPECT_EQ(kept->summary(late).endpoints, 600u);
    // The worst path's slack is seen at every pin on it, and nowhere is it worse.
    for (int mm : {early, late})
    {
        double seen = none;
        for (sta::graph::VertexId v = 0; v < kept->arrivals().graph().vertices().size(); ++v)
            if (kept->arrivals().graph().vertices()[v].drives)
                if (const double x = kept->slack(v, mm); x < seen)
                    seen = x;
        expect_near(seen, kept->summary(mm).worst);
    }
    for (int threads : {1, 8})
    {
        sta::util::Executor executor(threads);
        le::ext::ReadView view = f.session.read();
        const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
        const auto again = Slacks::run(view.root(),
                                       {.arrivals = kept->arrivals_ptr(),
                                        .binding = {*f.engine->corner_binding(view, corner, false), *f.engine->corner_binding(view, corner, true)},
                                        .libraries = f.engine->libraries(view.root())},
                                       &executor, nullptr);
        ASSERT_TRUE(again);
        ASSERT_EQ((*again)->endpoints().size(), kept->endpoints().size());
        for (std::size_t i = 0; i < kept->endpoints().size(); ++i)
        {
            EXPECT_EQ((*again)->endpoints()[i].endpoint, kept->endpoints()[i].endpoint);
            EXPECT_EQ((*again)->endpoints()[i].slack, kept->endpoints()[i].slack);
        }
        for (sta::graph::VertexId v = 0; v < kept->arrivals().graph().vertices().size(); ++v)
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                {
                    const double x = kept->slack(v, mm, rf), y = (*again)->slack(v, mm, rf);
                    EXPECT_TRUE(x == y || (std::isnan(x) && std::isnan(y)));
                }
    }
}

// Read, change one thing the kept result depends on, read again; then undo it,
// redo it and undo it.
TEST(Slacks, FollowsEachDependency)
{
    // A library whose flop needs more setup and hold; its other cells are missing.
    // Its checks have no timing_sense, unlike the other library's: still the same checks.
    auto other = [](const char *value)
    {
        return std::format("library (other) {{\n  time_unit : \"1ns\"; capacitive_load_unit (1, pf);\n"
                           "  cell (DFF_X1) {{ ff (IQ, IQN) {{ clocked_on : \"CK\"; next_state : \"D\"; }}\n"
                           "    pin (CK) {{ direction : input; clock : true; capacitance : 0.0018; }}\n"
                           "    pin (Q) {{ direction : output; function : \"IQ\";\n"
                           "      timing () {{ related_pin : \"CK\"; timing_type : rising_edge; timing_sense : non_unate; cell_rise (scalar) {{ values (\"0.1\"); }} cell_fall (scalar) {{ values (\"0.1\"); }}\n"
                           "        rise_transition (scalar) {{ values (\"0.01\"); }} fall_transition (scalar) {{ values (\"0.01\"); }} }} }}\n"
                           "    pin (D) {{ direction : input; capacitance : 0.0015;\n"
                           "      timing () {{ related_pin : \"CK\"; timing_type : setup_rising; rise_constraint (scalar) {{ values (\"{0}\"); }} fall_constraint (scalar) {{ values (\"{0}\"); }} }}\n"
                           "      timing () {{ related_pin : \"CK\"; timing_type : hold_rising; rise_constraint (scalar) {{ values (\"{0}\"); }} fall_constraint (scalar) {{ values (\"{0}\"); }} }} }} }}\n"
                           "}}\n",
                           value);
    };
    Timed f("crossing", crossing, {other("0.7")});
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 10 [get_ports cb]", "set_input_delay 1 -clock a [get_ports d]",
           "set_output_delay 1 -clock b [get_ports q]", "set_input_transition 0.1 [get_ports d]"});
    {
        le::ext::WriteView view = f.session.write("corner");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{"sta_tt_0p9v"}}));
    }
    struct Seen
    {
        double r1[2], r2[2], q[2];
        bool operator==(const Seen &) const = default;
    };
    auto see = [&]
    {
        const auto s = f.slacks();
        return Seen{{slack(*s, "r1/D", early), slack(*s, "r1/D", late)}, {slack(*s, "r2/D", early), slack(*s, "r2/D", late)}, {slack(*s, "q", early), slack(*s, "q", late)}};
    };
    const Seen base = see();
    EXPECT_EQ(f.slacks(), f.slacks()); // kept

    auto follows = [&](const char *what, auto change)
    {
        SCOPED_TRACE(what);
        change();
        const Seen changed = see();
        EXPECT_FALSE(changed == base);
        f.undo();
        EXPECT_TRUE(see() == base);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_TRUE(see() == changed);
        f.undo();
        EXPECT_TRUE(see() == base);
    };
    auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    follows("the clocks' periods", sdc("create_clock -name b -period 7 [get_ports cb]"));
    follows("the clocks' waveforms", sdc("create_clock -name b -period 10 -waveform {1 6} [get_ports cb]"));
    follows("clock latency", sdc("set_clock_latency 0.4 b"));
    follows("clock source latency", sdc("set_clock_latency -source 0.4 b"));
    follows("where a clock goes", sdc("set_sense -type clock -stop_propagation [get_pins r2/CK]"));
    follows("case analysis", sdc("set_case_analysis 0 [get_pins r2/D]"));
    follows("input transitions", sdc("set_input_transition 0.2 [get_ports d]"));
    follows("a drive", sdc("set_drive 1 [get_ports d]"));
    follows("a driving cell", sdc("set_driving_cell -lib_cell INV_X1 [get_ports d]"));
    follows("an ideal network", sdc("set_ideal_network [get_ports d]"));
    follows("transition_lower_pct", [&] { f.option("transition_lower_pct", "20"); });
    follows("transition_upper_pct", [&] { f.option("transition_upper_pct", "80"); });
    follows("clock transition", sdc("set_clock_transition 0.1 b"));
    follows("clock uncertainty", sdc("set_clock_uncertainty 0.1 b"));
    follows("clock uncertainty on a pin", sdc("set_clock_uncertainty 0.1 [get_pins r2/CK]"));
    follows("clock uncertainty between clocks", sdc("set_clock_uncertainty 0.1 -from a -to b"));
    follows("clock jitter", sdc("set_clock_jitter -clock a -cycle 0.1"));
    follows("clock groups", sdc("set_clock_groups -asynchronous -group a -group b"));
    follows("an input delay", sdc("set_input_delay 2 -clock a [get_ports d]"));
    follows("an output delay", sdc("set_output_delay 2 -clock b [get_ports q]"));
    follows("the output delay's own value",
            [&]
            {
                le::ext::WriteView view = f.session.write("value");
                for (const auto id : view.root().get_sta_mode_io_delays(f.mode))
                {
                    if (view.root().get_sta_io_delay(id)->output)
                    {
                        ASSERT_TRUE(view.update_sta_io_delay(id, {.value = 3 * ns}));
                    }
                }
            });
    follows("delays", sdc("set_load 0.05 [get_ports q]"));
    follows("a disabled check", sdc("set_disable_timing [get_cells r2]"));
    follows("setup off", [&] { ASSERT_TRUE(f.session.write("s").update_sta_scenario(f.scenario, {.setup = false})); });
    follows("hold off", [&] { ASSERT_TRUE(f.session.write("s").update_sta_scenario(f.scenario, {.hold = false})); });
    follows("the netlist",
            [&]
            {
                le::ext::WriteView view = f.session.write("cut");
                ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "u")));
            });
    follows("the corner's libraries",
            [&]
            {
                le::ext::WriteView view = f.session.write("corner");
                ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{"other"}}));
            });
    follows("the corner's early libraries",
            [&]
            {
                {
                    le::ext::WriteView view = f.session.write("corner");
                    ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.early_library_names = std::vector<std::string>{"other"}}));
                }
                EXPECT_NE(see().r1[early], base.r1[early]);
                EXPECT_EQ(see().r1[late], base.r1[late]);
            });
    follows("the scenario's corner",
            [&]
            {
                le::ext::WriteView view = f.session.write("corner");
                auto data = sta::model::default_corner("second");
                data.library_names = {"other"};
                const auto corner = view.create_sta_corner(data);
                ASSERT_TRUE(corner);
                ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.corner = *corner}));
            });
    follows("the scenario's mode",
            [&]
            {
                le::ext::WriteView view = f.session.write("mode");
                ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.mode = *sta::model::ensure_mode(view, "empty")}));
            });
    // What makes it an error comes and goes.
    f.sdc({"set_timing_derate -late -aocvm_guardband 1.1"});
    EXPECT_NE(f.refused(), "");
    f.undo();
    EXPECT_TRUE(see() == base);

    // A set_ideal_latency, which needs an ideal net.
    f.sdc({"set_ideal_network [get_ports d]"});
    const Seen ideal = see();
    f.sdc({"set_ideal_latency 0.3 [get_pins r1/D]"});
    expect_near(see().r1[late], ideal.r1[late] - 0.3 * ns);
    f.undo();
    EXPECT_TRUE(see() == ideal);
    f.sdc({"set_ideal_transition 0.3 [get_ports d]"});
    EXPECT_LT(see().r1[late], ideal.r1[late]);
    f.undo();
    EXPECT_TRUE(see() == ideal);
    f.undo();

    // clock_lcm_limit: 10 and 3.337 expand or not.
    f.sdc({"create_clock -name b -period 3.337 [get_ports cb]"});
    const Seen nearest = see();
    f.option("clock_lcm_limit", "20000");
    EXPECT_LT(see().r2[late], nearest.r2[late]);
    f.undo();
    EXPECT_TRUE(see() == nearest);
    f.undo();

    // The library's own data: read again with other checks.
    {
        le::ext::WriteView view = f.session.write("corner");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{"other"}}));
    }
    expect_near(see().r1[late], 8.3 * ns);
    {
        le::ext::WriteView view = f.session.write("library");
        std::vector<liberty::Result<liberty::BuildResult>> builds;
        builds.push_back(liberty::build_text(other("0.9"), "extra0.lib"));
        ASSERT_TRUE(liberty::load_libraries(view, std::move(builds), {"extra0.lib"}));
    }
    expect_near(see().r1[late], 8.1 * ns);

    // A forced link: a new graph with no database change.
    const auto before = f.slacks();
    {
        le::ext::ReadView view = f.session.read();
        ASSERT_TRUE(f.engine->link(view));
    }
    const auto after = f.slacks();
    EXPECT_NE(&after->arrivals().graph(), &before->arrivals().graph());
    expect_near(slack(*after, "r1/D", late), 8.1 * ns);
}

// What needs a design or data of its own: propagated clocks, parasitics and their
// options, three-state arcs, the current design.
TEST(Slacks, FollowsTheRest)
{
    Timed f("crossing", crossing);
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 10 [get_ports cb]", "set_clock_latency 0.4 b"});
    {
        std::shared_ptr<const sta::netlist::FlatNetlist> n;
        {
            le::ext::ReadView view = f.session.read();
            n = *f.engine->netlist(view);
        }
        // b couples to q in both corners; "big" has more ground capacitance.
        le::ext::WriteView view = f.session.write("extract");
        for (const char *name : {"small", "big"})
        {
            const le::RcCornerId corner = *view.create_rc_corner({.name = name});
            le::ext::ParasiticsBuilder far, near;
            const std::uint32_t y = far.add_node(), x = near.add_node();
            far.add_pin(y, n->pin_occurrence(n->find_pin("r2/Q")));
            const auto other = far.create(view, corner, n->net_occurrence(n->find_net("q")), "mock");
            ASSERT_TRUE(other);
            near.add_pin(x, n->pin_occurrence(n->find_pin("u/Z")));
            near.add_pin(x, n->pin_occurrence(n->find_pin("r2/D")));
            near.add_capacitor(x, (std::string_view(name) == "big" ? 0.03 : 0.01) * pf);
            near.add_coupling(x, *other, y, 0.01 * pf);
            ASSERT_TRUE(near.create(view, corner, n->net_occurrence(n->find_net("b")), "mock"));
        }
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.rc_corner_early = std::string("small")}));
    }
    auto at = [&](int mm) { return slack(*f.slacks(), "r2/D", mm); };
    const double setup = at(late), hold = at(early);
    auto undone = [&]
    {
        f.undo();
        EXPECT_EQ(at(late), setup);
        EXPECT_EQ(at(early), hold);
    };
    f.sdc({"set_propagated_clock b"});
    expect_near(at(late), setup - 0.4 * ns);
    undone();
    f.option("coupling_cap_factor", "2");
    EXPECT_LT(at(late), setup);
    undone();
    auto rc = [&](const le::StaCornerChanges &changes)
    {
        le::ext::WriteView view = f.session.write("rc corner");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, changes));
    };
    rc({.rc_corner_late = std::string("big")});
    EXPECT_LT(at(late), setup);
    EXPECT_EQ(at(early), hold);
    undone();
    rc({.rc_corner_early = std::string("big"), .rc_corner_late = std::string("small")});
    EXPECT_EQ(at(late), setup);
    EXPECT_GT(at(early), hold);
    undone();
    {
        // The parasitics themselves.
        le::ext::WriteView view = f.session.write("delete");
        for (const auto corner : view.root().get_rc_corner_ids())
            ASSERT_TRUE(view.delete_rc_corner(corner));
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.clear_rc_corner_early = true}));
    }
    EXPECT_GT(at(late), setup);
    undone();

    Timed t("tristate");
    t.sdc({"create_clock -name v -period 10", "set_input_delay 1 -clock v [get_ports en_a]", "set_output_delay 1 -clock v [get_ports out]"});
    EXPECT_NE(slack(*t.slacks(), "out", late), none);
    t.option("timing_disable_tristate_arcs", "true");
    EXPECT_EQ(slack(*t.slacks(), "out", late), none);
    t.undo();
    EXPECT_NE(slack(*t.slacks(), "out", late), none);

    // Slack through a register's reset, back to the reset itself.
    Timed c("reg2reg");
    c.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.6 -clock clk [get_ports rst_n]"});
    auto through = [](const Slacks &s, std::string_view pin) { return s.slack(load(s, pin), late); };
    const double d = slack(*c.slacks(), "r3/D", late), reset = through(*c.slacks(), "r1/RN");
    c.option("timing_enable_preset_clear_arcs", "true");
    const auto cleared = c.slacks();
    EXPECT_LT(slack(*cleared, "r3/D", late), d);
    EXPECT_LT(through(*cleared, "r1/RN"), reset);
    expect_near(through(*cleared, "r1/RN"), slack(*cleared, "r3/D", late));
    c.undo();
    EXPECT_EQ(slack(*c.slacks(), "r3/D", late), d);
    EXPECT_EQ(through(*c.slacks(), "r1/RN"), reset);

    Timed o("outer", R"(
module inner (a, z);
  input a;
  output z;
  INV_X1 u (.A(a), .Z(z));
endmodule
module outer (a, z);
  input a;
  output z;
  wire w;
  inner i (.a(a), .z(w));
  INV_X1 v (.A(w), .Z(z));
endmodule
)");
    o.sdc({"create_clock -name v -period 10", "set_input_delay 1 -clock v [get_ports a]", "set_output_delay 1 -clock v [get_ports z]"});
    const double z = slack(*o.slacks(), "z", late);
    EXPECT_NE(z, none);
    auto current = [&](const char *design)
    {
        le::ext::WriteView view = o.session.write("current");
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_outer"), design))));
    };
    current("inner");
    EXPECT_TRUE(o.slacks()->endpoints().empty());
    current("outer");
    EXPECT_EQ(slack(*o.slacks(), "z", late), z);
}

// Saved, and read into a new session with the library: the same slack.
TEST(Slacks, SavedAndReopened)
{
    Timed f("crossing", crossing);
    f.sdc({"create_clock -name a -period 10 [get_ports ca]", "create_clock -name b -period 4 [get_ports cb]", "create_clock -name c -period 3",
           "set_input_delay 1 -clock a [get_ports d]", "set_output_delay 1 -clock b -reference_pin [get_pins r2/CK] [get_ports q]",
           "set_output_delay 1 -clock c -clock_fall -add_delay [get_ports q]", "set_clock_uncertainty 0.2 [get_pins r2/CK]",
           "set_clock_uncertainty 0.3 -hold -from a -rise_to b", "set_clock_jitter -clock a -cycle 0.1", "set_clock_groups -asynchronous -group c -group a"});
    const auto before = f.slacks();
    ASSERT_TRUE(before);
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_slacks_{}.led", getpid());
    ASSERT_TRUE(f.session.write().write_db(path.string()));

    le::Session reopened;
    le::StaScenarioId scenario;
    {
        le::ext::WriteView view = reopened.write("reopen");
        const auto read = view.read_db(path.string());
        std::filesystem::remove(path);
        ASSERT_TRUE(read) << read.error();
        const std::vector<std::string> libs{(liberty_data_dir / "sta_tt_0p9v_nldm.lib").string()};
        ASSERT_TRUE(liberty::load_libraries(view, liberty::build_files(libs), libs));
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_crossing"), "crossing"))));
        scenario = (*sta::model::ensure_scenarios(view)).front();
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    le::ext::ReadView view = reopened.read();
    const auto after = sta::engine(ctx)->slacks(view, scenario);
    ASSERT_TRUE(after) << after.error().text;
    for (const char *pin : {"r1/D", "r2/D", "q"})
    {
        const auto x = checks(*before, pin), y = checks(**after, pin);
        ASSERT_EQ(x.size(), y.size()) << pin;
        EXPECT_FALSE(x.empty());
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            EXPECT_EQ(x[i].slack(), y[i].slack()) << pin;
            EXPECT_EQ(x[i].uncertainty, y[i].uncertainty) << pin;
        }
    }
}

// A delay on one port of an earlier list is the only one there.
TEST(Slacks, DelaysOnPartOfAList)
{
    const std::string two = "module two (clk, d, y0, y1);\n  input clk, d;\n  output y0, y1;\n  DFF_X1 r (.D(d), .CK(clk), .Q(y0));\n"
                            "  DFF_X1 s (.D(d), .CK(clk), .Q(y1));\nendmodule\n";
    Timed f("two", two), alone("two", two);
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_output_delay 0.5 -clock clk [get_ports {y0 y1}]"});
    alone.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_output_delay 0.1 -clock clk [get_ports y0]", "set_output_delay 0.5 -clock clk [get_ports y1]"});
    const double before = slack(*f.slacks(), "y0", late);
    f.sdc({"set_output_delay 0.1 -clock clk [get_ports y0]"});
    expect_near(slack(*f.slacks(), "y0", late), before + 0.4 * ns);
    for (const char *port : {"y0", "y1"})
        for (int mm : {early, late})
            EXPECT_EQ(slack(*f.slacks(), port, mm), slack(*alone.slacks(), port, mm)) << port;
    f.undo();
    EXPECT_EQ(slack(*f.slacks(), "y0", late), before);

    // Input delays, seen at the registers.
    f.sdc({"set_input_delay 0.6 -clock clk [concat [get_ports d] [get_pins r/D]]"});
    const double at_s = slack(*f.slacks(), "s/D", late);
    f.sdc({"set_input_delay 0.2 -clock clk [get_ports d]"});
    expect_near(slack(*f.slacks(), "s/D", late), at_s + 0.4 * ns);
}
