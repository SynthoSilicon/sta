// Clock propagation (STA-060, plan §5.8.2): ideal and propagated latencies,
// senses through inverters, muxes and XORs, set_sense, generated clocks'
// waveforms and source latencies, their order and cycles, clocks used as
// data, inferred clock gates, and the SDC queries that follow clocks.
// Expected delays come from the synthetic library's closed forms.

#include "engine/engine.hpp"
#include "model/scenario.hpp"
#include "search/clock_arrivals.hpp"
#include "search/clock_network.hpp"

#include "sdc_fixture.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <format>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace sta::search;
    using namespace sta::delaycalc;
    using sta::netlist::Index;
    using sta::test::SdcFixture;

    constexpr double ns = 1e-9, pf = 1e-12;

    // A closed-form table value: a + b·slew + c·load (ns, pF; slews 20-80 %).
    struct Linear
    {
        double a, b, c;
        double operator()(double slew, double load) const { return (a + b * slew / ns + c * load / pf) * ns; }
    };
    const Linear ckbuf_rise{0.029, 0.23, 2.3}, ckbuf_fall{0.027, 0.18, 1.9}, ckbuf_rise_t{0.016, 0.115, 4.6}, ckbuf_fall_t{0.014, 0.095, 3.6};
    const Linear inv_rise{0.023, 0.21, 2.1}, inv_fall{0.021, 0.16, 1.7};
    const Linear dff_rise{0.08, 0.12, 2.2}, dff_fall{0.07, 0.1, 1.8};
    constexpr double ck_cap = 0.0018 * pf, inv_cap = 0.002 * pf;

    struct Clocks : SdcFixture
    {
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);
        le::StaScenarioId scenario;

        explicit Clocks(const std::string &design, const std::string &text = {}) : SdcFixture(design, text)
        {
            le::ext::WriteView view = session.write("scenarios");
            scenario = (*sta::model::ensure_scenarios(view)).front();
        }

        void sdc(std::initializer_list<const char *> commands)
        {
            for (const char *command : commands)
            {
                auto result = run(command);
                EXPECT_TRUE(result) << command << ": " << (result ? "" : result.error().text);
            }
        }

        std::shared_ptr<const ClockArrivals> arrivals()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->clock_arrivals(view, scenario);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return result ? *result : nullptr;
        }

        std::shared_ptr<const ClockNetwork> network()
        {
            le::ext::ReadView view = session.read();
            return *engine->clock_network(view, mode);
        }

        std::uint64_t reported(std::string_view id) const
        {
            auto c = engine->messages().count(id);
            return c ? c->count : 0;
        }
    };

    sta::graph::VertexId vertex(const ClockNetwork &n, std::string_view pin)
    {
        const Index p = n.graph().netlist().find_pin(pin);
        EXPECT_NE(p, sta::netlist::none) << pin;
        return n.graph().vertex(p, true);
    }

    const ClockPoint *point(const ClockNetwork &n, std::string_view clock, std::string_view pin)
    {
        const int c = n.clock(clock);
        EXPECT_GE(c, 0) << clock;
        const int p = n.point(c, vertex(n, pin));
        return p < 0 ? nullptr : &n.points(c)[static_cast<std::size_t>(p)];
    }

    // -1 for no arrival (so a missing one fails a comparison readably).
    double at(const ClockArrivals &a, std::string_view clock, std::string_view pin, int mm, int edge, int rf)
    {
        const int c = a.network().clock(clock);
        const int p = a.network().point(c, vertex(a.network(), pin));
        const double v = p < 0 ? -1 : a.arrival(c, p, mm, edge, rf);
        return v == v ? v : -1;
    }

    const Clock &clock(const ClockNetwork &n, std::string_view name) { return n.clocks().at(static_cast<std::size_t>(n.clock(name))); }

    void expect_near(double actual, double expected) { EXPECT_NEAR(actual, expected, std::abs(expected) * 1e-9 + 1e-21); }

    void expect_waveform(const ClockNetwork &n, std::string_view name, double period, std::vector<double> waveform)
    {
        const Clock &c = clock(n, name);
        ASSERT_TRUE(c.valid) << name;
        EXPECT_NEAR(c.period, period * ns, 1e-18) << name;
        ASSERT_EQ(c.waveform.size(), waveform.size()) << name;
        for (std::size_t i = 0; i < waveform.size(); ++i)
            EXPECT_NEAR(c.waveform[i], waveform[i] * ns, 1e-18) << name << " edge " << i;
    }

    // clk -> CKBUF -> two flops, one of them behind an inverter.
    const char *const tree = R"(
module tree (clk, d, q1, q2);
  input clk, d;
  output q1, q2;
  wire ck, ckn;
  CKBUF_X1 b (.A(clk), .Z(ck));
  INV_X1 i (.A(ck), .Z(ckn));
  DFF_X1 r1 (.D(d), .CK(ck), .Q(q1));
  DFF_X1 r2 (.D(d), .CK(ckn), .Q(q2));
endmodule
)";
}

TEST(ClockNetwork, IdealLatency)
{
    Clocks f("tree", tree);
    f.sdc({"create_clock -name clk -period 10 [get_ports clk]", "set_clock_latency -source -early 0.1 clk", "set_clock_latency -source -late 0.3 clk",
           "set_clock_latency -rise 0.5 clk", "set_clock_latency -fall 0.6 clk"});
    auto a = f.arrivals();
    // Source latency everywhere, network latency at the clock pins only, by
    // the transition there. No cell or wire delay.
    expect_near(at(*a, "clk", "clk", late, rise, rise), 0.3 * ns);
    expect_near(at(*a, "clk", "b/Z", late, rise, rise), 0.3 * ns);
    expect_near(at(*a, "clk", "r1/CK", late, rise, rise), 0.8 * ns);
    expect_near(at(*a, "clk", "r1/CK", early, rise, rise), 0.6 * ns);
    expect_near(at(*a, "clk", "r1/CK", late, fall, fall), 0.9 * ns);
    // Behind the inverter the falling clock edge rises.
    expect_near(at(*a, "clk", "r2/CK", late, fall, rise), 0.8 * ns);
    expect_near(at(*a, "clk", "r2/CK", late, rise, fall), 0.9 * ns);
    EXPECT_EQ(at(*a, "clk", "r2/CK", late, rise, rise), -1);
    EXPECT_EQ(a->raw(0, a->network().point(0, vertex(a->network(), "r1/CK")), late, rise, rise), 0.3 * ns);

    // A pin's latency replaces the clock's for the clock pins past it, and
    // only for the clocks it names.
    f.sdc({"create_clock -name other -period 4 -add [get_ports clk]", "set_clock_latency 0.2 [get_pins i/Z] -clock clk"});
    a = f.arrivals();
    expect_near(at(*a, "clk", "r2/CK", late, fall, rise), 0.5 * ns);
    expect_near(at(*a, "clk", "r1/CK", late, rise, rise), 0.8 * ns);
    expect_near(at(*a, "other", "r2/CK", late, fall, rise), 0.0);

    // A case that isn't set is 0; -source on the source's pin wins.
    f.sdc({"set_clock_latency -max 0.7 other", "set_clock_latency -source 0.05 [get_ports clk] -clock other",
           "set_clock_latency -source 0.4 [get_pins r1/CK]"});
    a = f.arrivals();
    expect_near(at(*a, "other", "r1/CK", late, rise, rise), 0.75 * ns);
    expect_near(at(*a, "other", "r1/CK", early, rise, rise), 0.05 * ns);
    EXPECT_EQ(f.reported("STA-SRC-009"), 1u);
}

TEST(ClockNetwork, PropagatedLatency)
{
    Clocks f("tree", tree);
    f.sdc({"create_clock -name clk -period 10 [get_ports clk]", "set_clock_latency -source 0.1 clk", "set_clock_latency 0.5 clk",
           "set_input_transition 0.08 [get_ports clk]", "set_propagated_clock clk"});
    auto a = f.arrivals();
    // 0.08 between 10 % and 90 % is 0.06 between the library's 20 % and 80 %.
    const double load = ck_cap + inv_cap, slew = 0.06 * ns;
    const double buf_r = ckbuf_rise(slew, load), buf_f = ckbuf_fall(slew, load);
    expect_near(at(*a, "clk", "r1/CK", late, rise, rise), 0.1 * ns + buf_r);
    expect_near(at(*a, "clk", "r1/CK", early, fall, fall), 0.1 * ns + buf_f);
    expect_near(at(*a, "clk", "r2/CK", late, rise, fall), 0.1 * ns + buf_r + inv_fall(ckbuf_rise_t(slew, load), ck_cap));
    expect_near(at(*a, "clk", "r2/CK", late, fall, rise), 0.1 * ns + buf_f + inv_rise(ckbuf_fall_t(slew, load), ck_cap));

    // A drive resistance on the port delays the clock too.
    f.sdc({"set_drive 2 [get_ports clk]"});
    a = f.arrivals();
    expect_near(at(*a, "clk", "clk", late, rise, rise), 0.1 * ns + 2000 * 0.0025 * pf);

    // The later of a latency and set_propagated_clock on the clock decides.
    f.sdc({"set_clock_latency 0.4 clk"});
    a = f.arrivals();
    expect_near(at(*a, "clk", "r1/CK", late, rise, rise), 0.5 * ns);
}

TEST(ClockNetwork, PropagatedFromAPin)
{
    Clocks f("tree", tree);
    f.sdc({"create_clock -name clk -period 10 [get_ports clk]", "set_clock_latency 0.5 clk", "set_propagated_clock [get_pins i/A]"});
    auto a = f.arrivals();
    // Ideal to r1; computed from the inverter's input on.
    expect_near(at(*a, "clk", "r1/CK", late, rise, rise), 0.5 * ns);
    expect_near(at(*a, "clk", "r2/CK", late, fall, rise), inv_rise(0, ck_cap));
    // And the other way round: a latency on a pin ends the computed part.
    f.sdc({"set_propagated_clock clk", "set_clock_latency 0.25 [get_pins i/Z]"});
    a = f.arrivals();
    EXPECT_TRUE(point(a->network(), "clk", "r1/CK")->propagated);
    EXPECT_FALSE(point(a->network(), "clk", "r2/CK")->propagated);
    expect_near(at(*a, "clk", "r2/CK", late, fall, rise), 0.25 * ns);
}

TEST(ClockNetwork, IdealSlews)
{
    Clocks f("tree", tree);
    f.sdc({"create_clock -name clk -period 10 [get_ports clk]", "set_input_transition 0.4 [get_ports clk]", "set_clock_transition -max 0.08 clk",
           "set_clock_transition -min 0.04 clk"});
    auto a = f.arrivals();
    const DelayCalc &dc = *a->delays_ptr();
    const auto &n = a->network();
    // 0 inside the network, the clock's transition (10-90 %) at clock pins:
    // clock-to-output delays use it.
    EXPECT_EQ(dc.slew(vertex(n, "b/Z"), late, rise), 0.0);
    expect_near(dc.slew(vertex(n, "r1/CK"), late, rise), 0.1 * ns);
    expect_near(dc.slew(vertex(n, "r1/CK"), early, rise), 0.05 * ns);
    dc.graph().for_each_out(vertex(n, "r1/CK"), [&](sta::graph::EdgeId e) { expect_near(dc.edge(e).delay[late][rise][rise], dff_rise(0.06 * ns, 0)); });
    // Computed again for a propagated clock.
    f.sdc({"set_propagated_clock clk"});
    a = f.arrivals();
    expect_near(a->delays_ptr()->slew(vertex(a->network(), "r1/CK"), late, rise) * 0.6, ckbuf_rise_t(0.3 * ns, ck_cap + inv_cap));
}

TEST(ClockNetwork, SensesThroughAMux)
{
    Clocks f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.5 -waveform {0 0.6} [get_ports clk_b]",
           "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]",
           "create_clock -name test -period 8 [get_ports sel]"});
    auto n = f.network();
    // Both data inputs pass as they are; the select makes both transitions.
    EXPECT_EQ(point(*n, "clk_a", "rm/CK")->reach, reach_positive);
    EXPECT_EQ(point(*n, "div2", "rm/CK")->reach, reach_positive);
    EXPECT_EQ(point(*n, "test", "rm/CK")->reach, 0b1111);
    EXPECT_EQ(n->at(vertex(*n, "rm/CK")).size(), 3u);
    // The master doesn't go through the divider, nor any clock through a register.
    EXPECT_FALSE(point(*n, "clk_a", "div/Q"));
    EXPECT_FALSE(point(*n, "clk_a", "ra/Q"));
}

TEST(ClockNetwork, SetSense)
{
    const std::string xored = R"(
module xored (clk, inv, d, q);
  input clk, inv, d;
  output q;
  wire ck;
  XOR2_X1 x (.A(clk), .B(inv), .Z(ck));
  DFF_X1 r (.D(d), .CK(ck), .Q(q));
endmodule
)";
    Clocks f("xored", xored);
    f.sdc({"create_clock -name c1 -period 2 [get_ports clk]", "create_clock -name c2 -period 3 -add [get_ports clk]"});
    EXPECT_EQ(point(*f.network(), "c1", "r/CK")->reach, 0b1111);
    f.sdc({"set_sense -negative -clocks c1 [get_pins x/Z]"});
    EXPECT_EQ(point(*f.network(), "c1", "r/CK")->reach, reach_negative);
    EXPECT_EQ(point(*f.network(), "c2", "r/CK")->reach, 0b1111);
    // Both edges of the pulse come from the clock's rising edge.
    f.sdc({"set_sense -pulse rise_triggered_high_pulse [get_pins x/Z]"});
    EXPECT_EQ(point(*f.network(), "c2", "r/CK")->reach, reach_bit(rise, rise) | reach_bit(rise, fall));
    f.sdc({"set_sense -stop_propagation -clocks c2 [get_pins x/Z]"});
    EXPECT_FALSE(point(*f.network(), "c2", "x/Z"));
    EXPECT_FALSE(point(*f.network(), "c2", "r/CK"));
    EXPECT_EQ(f.reported("STA-SRC-007"), 0u);
    // A sense the clock can't have there is ignored.
    f.sdc({"set_sense -negative [get_pins x/A]"});
    EXPECT_EQ(point(*f.network(), "c1", "x/A")->reach, reach_positive);
    EXPECT_GE(f.reported("STA-SRC-007"), 1u);
}

TEST(ClockNetwork, GeneratedWaveforms)
{
    Clocks f("hier");
    f.sdc({"create_clock -name clk -period 10 -waveform {1 5} [get_ports clk]"});
    auto derived = [&](const std::string &options, double period, std::vector<double> waveform)
    {
        SCOPED_TRACE(options);
        auto made = f.run("create_generated_clock -name g -source [get_ports clk] " + options + " [get_pins u_mid1/u_leaf/u_ff/Q]");
        ASSERT_TRUE(made) << made.error().text;
        expect_waveform(*f.network(), "g", period, waveform);
        // And as the command stored it.
        const auto stored = STA_ALL(f, clock, clocks).back();
        EXPECT_NEAR(stored.period, period * ns, 1e-18);
        ASSERT_EQ(stored.waveform.size(), waveform.size());
        EXPECT_NEAR(stored.waveform[1], waveform[1] * ns, 1e-18);
    };
    derived("-divide_by 1", 10, {1, 5});
    derived("-divide_by 2", 20, {1, 11});
    derived("-divide_by 3", 30, {1, 16});
    derived("-divide_by 1 -invert", 10, {5, 11});
    derived("-divide_by 2 -invert", 20, {11, 21});
    derived("-divide_by 1 -preinvert", 10, {5, 11});
    derived("-multiply_by 2", 5, {0.5, 2.5});
    derived("-multiply_by 2 -duty_cycle 50", 5, {0.5, 3});
    derived("-edges {1 3 5}", 20, {1, 11});
    derived("-edges {2 3 6}", 20, {5, 11});
    derived("-edges {1 2 3} -edge_shift {0 1 0}", 10, {1, 6});
    derived("-divide_by 1 -combinational", 10, {1, 5});
}

TEST(ClockNetwork, WaveformsFollowTheMaster)
{
    Clocks f("hier");
    // Made before its master, so the command could derive nothing.
    f.sdc({"create_generated_clock -name g -source [get_ports clk] -divide_by 2 [get_pins u_mid1/u_leaf/u_ff/Q]"});
    EXPECT_FALSE(clock(*f.network(), "g").valid);
    EXPECT_EQ(f.reported("STA-SRC-001"), 1u);
    f.sdc({"create_clock -name clk -period 10 [get_ports clk]"});
    expect_waveform(*f.network(), "g", 20, {0, 10});
    {
        le::ext::WriteView view = f.session.write("period");
        const auto id = view.root().get_sta_mode_clocks(f.mode).back();
        le::StaClockChanges changes;
        changes.period = 6 * ns;
        changes.waveform = std::vector<double>{0, 3 * ns};
        ASSERT_TRUE(view.update_sta_clock(id, changes));
    }
    expect_waveform(*f.network(), "g", 12, {0, 6});
    // The network is kept while nothing it was built from changes.
    EXPECT_EQ(f.network(), f.network());
    // Shifted edges that no longer increase.
    f.sdc({"create_generated_clock -name bad -source [get_ports clk] -edges {1 2 3} -edge_shift {0 0 0} [get_pins u_out/Z]"});
    {
        le::ext::WriteView view = f.session.write("shift");
        const auto id = view.root().get_sta_mode_clocks(f.mode).back();
        le::StaClockChanges changes;
        changes.edge_shift = std::vector<double>{4 * ns, 0, 0};
        ASSERT_TRUE(view.update_sta_clock(id, changes));
    }
    EXPECT_FALSE(clock(*f.network(), "bad").valid);
    EXPECT_EQ(f.reported("STA-SRC-008"), 1u);
}

TEST(ClockNetwork, DividerSourceLatency)
{
    Clocks f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "set_clock_latency -source 0.1 clk_a", "set_clock_latency 0.4 clk_a",
           "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    // An ideal master: no delays, but its network latency where it enters the
    // divider, so both clocks' registers line up.
    auto a = f.arrivals();
    const int div2 = a->network().clock("div2");
    EXPECT_TRUE(clock(a->network(), "div2").paths[0].through_register);
    expect_near(a->source_latency(div2, 0, late, rise), 0.5 * ns);
    expect_near(at(*a, "div2", "rm/CK", late, rise, rise), 0.5 * ns);

    // Propagated: through CK -> Q, both edges launched by the master's rise.
    f.sdc({"set_propagated_clock clk_a"});
    a = f.arrivals();
    const DelayCalc &dc = *a->delays_ptr();
    const double load_r = dc.load(vertex(a->network(), "div/Q"), late, rise), load_f = dc.load(vertex(a->network(), "div/Q"), late, fall);
    EXPECT_GT(load_r, 0.0);
    expect_near(a->source_latency(div2, 0, late, rise), 0.1 * ns + dff_rise(0, load_r));
    expect_near(a->source_latency(div2, 0, late, fall), 0.1 * ns + dff_fall(0, load_f));
    // div2 itself is still ideal; from the CK pin the answer is the same.
    EXPECT_FALSE(point(a->network(), "div2", "rm/CK")->propagated);
    f.sdc({"create_generated_clock -name div2 -source [get_pins div/CK] -divide_by 2 [get_pins div/Q]"});
    a = f.arrivals();
    expect_near(a->source_latency(a->network().clock("div2"), 0, late, rise), 0.1 * ns + dff_rise(0, load_r));

    // A source latency of its own wins, for the cases it sets.
    f.sdc({"set_clock_latency -source -late 0.9 div2"});
    a = f.arrivals();
    expect_near(a->source_latency(a->network().clock("div2"), 0, late, rise), 0.9 * ns);
    expect_near(a->source_latency(a->network().clock("div2"), 0, early, rise), 0.1 * ns + dff_rise(0, load_r));
    for (const char *id : {"STA-SRC-004", "STA-SRC-005", "STA-SRC-006"})
        EXPECT_EQ(f.reported(id), 0u) << id;
}

// An ideal master's network latency gets to the divider's clock pin, so the
// divided clock starts from it and adds its own: the latencies sum.
TEST(ClockNetwork, IdealLatenciesSumThroughADivider)
{
    auto expect = [](std::initializer_list<const char *> latencies, double master, double divided)
    {
        for (const char *source : {"[get_ports clk_a]", "[get_pins div/CK]"})
        {
            SCOPED_TRACE(std::format("{} {}", *latencies.begin(), source));
            Clocks f("multiclock");
            const std::string div2 = std::format("create_generated_clock -name div2 -source {} -divide_by 2 [get_pins div/Q]", source);
            f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", div2.c_str()});
            f.sdc(latencies);
            auto a = f.arrivals();
            expect_near(at(*a, "clk_a", "ra/CK", late, rise, rise), master * ns);
            expect_near(at(*a, "div2", "rm/CK", late, rise, rise), divided * ns);
        }
    };
    expect({"set_clock_latency 0.5 [all_clocks]"}, 0.5, 1.0);
    expect({"set_clock_latency 0.5 clk_a"}, 0.5, 0.5);
    expect({"set_clock_latency 0.5 clk_a", "set_clock_latency 0.2 div2"}, 0.5, 0.7);
    // A source latency on the divided clock replaces what comes from its master.
    expect({"set_clock_latency 0.5 [all_clocks]", "set_clock_latency -source 0 div2"}, 0.5, 0.5);
}

// Errors the command itself gives; the clocks there stay as they were.
TEST(ClockNetwork, AmbiguousOrDifferentMastersAreErrors)
{
    Clocks f("multiclock");
    auto names = [&]
    {
        std::string out;
        for (const auto &c : STA_ALL(f, clock, clocks))
            out += c.name + " ";
        return out;
    };
    f.sdc({"create_clock -name slow -period 4 [get_ports clk_a]", "create_clock -name fast -period 1 -add [get_ports clk_a]"});
    // Both are defined on the -source port itself.
    auto refused = f.run("create_generated_clock -name g -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]");
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().id, "STA-SDC-056");
    EXPECT_NE(refused.error().text.find("slow, fast"), std::string::npos) << refused.error().text;
    EXPECT_NE(refused.error().text.find("-master_clock"), std::string::npos) << refused.error().text;
    EXPECT_EQ(names(), "slow fast ");

    // A second one from another master needs -add.
    f.sdc({"create_generated_clock -name gs -master_clock slow -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    refused = f.run("create_generated_clock -name gf -master_clock fast -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]");
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().id, "STA-SDC-057");
    EXPECT_NE(refused.error().text.find("-add"), std::string::npos) << refused.error().text;
    EXPECT_EQ(names(), "slow fast gs ");
    f.sdc({"create_generated_clock -name gf -master_clock fast -add -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    EXPECT_EQ(names(), "slow fast gs gf ");
    expect_waveform(*f.network(), "gs", 8, {0, 4});
    expect_waveform(*f.network(), "gf", 2, {0, 1});

    // The same master without -add still replaces; so does the same name.
    Clocks same("multiclock");
    same.sdc({"create_clock -name a -period 4 [get_ports clk_a]", "create_generated_clock -name g1 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]",
              "create_generated_clock -name g2 -source [get_pins div/CK] -divide_by 4 [get_pins div/Q]",
              "create_generated_clock -name g3 -master_clock a -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]",
              "create_clock -name b -period 3 [get_ports clk_b]",
              "create_generated_clock -name g3 -master_clock b -source [get_ports clk_b] -divide_by 2 [get_pins div/Q]"});
    EXPECT_EQ(STA_ALL(same, clock, clocks).size(), 3u);
    EXPECT_EQ(same.error("create_generated_clock -name g4 -source [get_pins div/CK] -divide_by 2 [get_pins div/Q]"), "STA-SDC-057");
}

// Reading an SDC file again redefines its clocks, those with -add too.
TEST(ClockNetwork, ReadingTheSameClocksAgain)
{
    Clocks f("multiclock");
    for (int pass = 0; pass < 2; ++pass)
    {
        SCOPED_TRACE(pass);
        f.sdc({"create_clock -name slow -period 4 [get_ports clk_a]", "create_clock -name fast -period 1 -add [get_ports clk_a]",
               "create_generated_clock -name gs -master_clock slow -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]",
               "create_generated_clock -name gf -master_clock fast -add -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
        EXPECT_EQ(STA_ALL(f, clock, clocks).size(), 4u);
        expect_waveform(*f.network(), "gs", 8, {0, 4});
        expect_waveform(*f.network(), "gf", 2, {0, 1});
    }
}

// Masters that aren't known when the command runs.
TEST(ClockNetwork, MastersKnownOnlyLater)
{
    Clocks f("multiclock");
    // No clock yet: the same -source pin means the same master, whichever it
    // will be; another pin might not, so nothing is dropped.
    f.sdc({"create_generated_clock -name g1 -source [get_ports clk_a] -divide_by 2 [get_pins ckmux/Z]",
           "create_generated_clock -name g2 -source [get_ports clk_a] -divide_by 4 [get_pins ckmux/Z]"});
    EXPECT_EQ(f.error("create_generated_clock -name g3 -source [get_ports clk_b] -divide_by 2 [get_pins ckmux/Z]"), "STA-SDC-057");
    EXPECT_EQ(STA_ALL(f, clock, clocks).back().name, "g2");
    // One clock made later is the master; a second makes it ambiguous, and
    // taking that one away again puts it right.
    f.sdc({"create_clock -name a -period 1 [get_ports clk_a]"});
    expect_waveform(*f.network(), "g2", 4, {0, 2});
    EXPECT_EQ(f.reported("STA-SRC-003"), 0u);
    f.sdc({"create_clock -name b -period 2 -add [get_ports clk_a]"});
    EXPECT_FALSE(clock(*f.network(), "g2").valid);
    EXPECT_EQ(f.reported("STA-SRC-003"), 1u);
    f.sdc({"remove_clock b"});
    expect_waveform(*f.network(), "g2", 4, {0, 2});
}

TEST(ClockNetwork, CombinationalSourceLatency)
{
    Clocks f("tree", tree);
    f.sdc({"create_clock -name clk -period 10 [get_ports clk]", "set_propagated_clock clk",
           "create_generated_clock -name n -source [get_ports clk] -divide_by 1 -invert -combinational [get_pins i/Z]"});
    auto a = f.arrivals();
    const auto &n = a->network();
    expect_waveform(n, "n", 10, {5, 10});
    // Its rise is the master's fall, through the buffer and the inverter.
    const double load = ck_cap + inv_cap;
    expect_near(a->source_latency(n.clock("n"), 0, late, rise), ckbuf_fall(0, load) + inv_rise(ckbuf_fall_t(0, load), ck_cap));
    expect_near(a->source_latency(n.clock("n"), 0, late, fall), ckbuf_rise(0, load) + inv_fall(ckbuf_rise_t(0, load), ck_cap));
    // The master stops where the generated clock starts.
    EXPECT_FALSE(point(n, "clk", "r2/CK"));
    EXPECT_TRUE(point(n, "clk", "i/A")->clock_path);
    EXPECT_EQ(f.reported("STA-SRC-006"), 0u);
    // Without -invert its edges aren't those the inverter makes.
    f.sdc({"create_generated_clock -name n -source [get_ports clk] -divide_by 1 [get_pins i/Z]"});
    a = f.arrivals();
    EXPECT_EQ(f.reported("STA-SRC-006"), 1u);
    expect_near(a->source_latency(a->network().clock("n"), 0, late, rise), ckbuf_fall(0, load) + inv_rise(ckbuf_fall_t(0, load), ck_cap));
}

TEST(ClockNetwork, GeneratedClockOrderAndCycles)
{
    const std::string ripple = R"(
module ripple (clk, d, q);
  input clk, d;
  output q;
  wire q1, q2, n1, n2;
  DFF_X1 f1 (.D(n1), .CK(clk), .Q(q1));
  INV_X1 i1 (.A(q1), .Z(n1));
  DFF_X1 f2 (.D(n2), .CK(q1), .Q(q2));
  INV_X1 i2 (.A(q2), .Z(n2));
  DFF_X1 r (.D(d), .CK(q2), .Q(q));
endmodule
)";
    Clocks f("ripple", ripple);
    // Made in the wrong order: div4's master is div2, which comes later.
    f.sdc({"create_generated_clock -name div4 -source [get_pins f2/CK] -divide_by 2 [get_pins f2/Q]",
           "create_generated_clock -name div2 -source [get_pins f1/CK] -divide_by 2 [get_pins f1/Q]",
           "create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk", "set_propagated_clock div2", "set_propagated_clock div4"});
    auto a = f.arrivals();
    expect_waveform(a->network(), "div4", 4, {0, 2});
    ASSERT_EQ(a->network().ranks().size(), 3u);
    const double q1 = dff_rise(0, a->delays_ptr()->load(vertex(a->network(), "f1/Q"), late, rise));
    expect_near(a->source_latency(a->network().clock("div2"), 0, late, rise), q1);
    // div4 starts from where div2's arrival at f2/CK leaves off.
    const auto &dc = *a->delays_ptr();
    const double ck_slew = dc.slew(vertex(a->network(), "f2/CK"), late, rise) * 0.6;
    expect_near(at(*a, "div4", "r/CK", late, rise, rise), q1 + dff_rise(ck_slew, dc.load(vertex(a->network(), "f2/Q"), late, rise)));
    EXPECT_EQ(f.reported("STA-SRC-001"), 0u);

    // Each the other's master: neither has a waveform, nor what hangs off
    // them; the rest is timed.
    f.sdc({"create_generated_clock -name div2 -master_clock div4 -source [get_pins f1/CK] -divide_by 2 [get_pins f1/Q]"});
    a = f.arrivals();
    EXPECT_EQ(f.reported("STA-SRC-002"), 1u);
    EXPECT_FALSE(clock(a->network(), "div2").valid);
    EXPECT_FALSE(clock(a->network(), "div4").valid);
    EXPECT_TRUE(clock(a->network(), "clk").valid);
    EXPECT_EQ(at(*a, "div4", "r/CK", late, rise, rise), -1);
    EXPECT_EQ(at(*a, "clk", "f1/CK", late, rise, rise), 0.0);
}

TEST(ClockNetwork, ChoosingTheMaster)
{
    Clocks f("multiclock");
    f.sdc({"create_clock -name slow -period 4 [get_ports clk_a]", "create_clock -name fast -period 1 -add [get_ports clk_a]",
           "create_generated_clock -name g -source [get_pins div/CK] -divide_by 2 [get_pins div/Q]"});
    // Two clocks reach the pin, which the command can't see: no waveform, and
    // the other clocks are timed.
    EXPECT_FALSE(clock(*f.network(), "g").valid);
    EXPECT_TRUE(clock(*f.network(), "slow").valid);
    EXPECT_EQ(f.reported("STA-SRC-003"), 1u);
    EXPECT_EQ(at(*f.arrivals(), "g", "rm/CK", late, rise, rise), -1);
    // -add and -master_clock make one for each.
    f.sdc({"remove_generated_clock g", "create_generated_clock -name gs -master_clock slow -source [get_pins div/CK] -divide_by 2 [get_pins div/Q]",
           "create_generated_clock -name gf -master_clock fast -add -source [get_pins div/CK] -divide_by 2 [get_pins div/Q]"});
    auto n = f.network();
    expect_waveform(*n, "gs", 8, {0, 4});
    expect_waveform(*n, "gf", 2, {0, 1});
    EXPECT_TRUE(point(*n, "gs", "rm/CK") && point(*n, "gf", "rm/CK"));
    // A master that doesn't reach the pin; a pin with no way to the clock.
    f.sdc({"create_clock -name b -period 3 [get_ports clk_b]",
           "create_generated_clock -name lost -master_clock b -source [get_pins ra/CK] -divide_by 1 [get_pins ckmux/Z]"});
    EXPECT_DOUBLE_EQ(f.arrivals()->source_latency(f.network()->clock("lost"), 0, late, rise), 0.0);
    EXPECT_EQ(f.reported("STA-SRC-004"), 1u);
    f.sdc({"set_clock_latency -source 0.2 b", "create_generated_clock -name pll -source [get_ports clk_b] -multiply_by 2 [get_pins ckmux/Z]"});
    expect_near(f.arrivals()->source_latency(f.network()->clock("pll"), 0, late, rise), 0.2 * ns);
    EXPECT_EQ(f.reported("STA-SRC-005"), 1u);
}

TEST(ClockNetwork, ClocksUsedAsDataAndGates)
{
    Clocks f("gated");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    auto n = f.network();
    // Through the integrated cell and the NAND; the enable isn't on it.
    EXPECT_TRUE(point(*n, "clk", "r1/CK")->sink);
    EXPECT_TRUE(point(*n, "clk", "icg/CK")->sink);
    EXPECT_EQ(point(*n, "clk", "gate/Z")->reach, reach_negative);
    EXPECT_EQ(point(*n, "clk", "r3/CK")->reach, reach_positive);
    EXPECT_FALSE(point(*n, "clk", "gate/B"));
    // The NAND is an AND-type gate; the integrated cell has its own checks.
    ASSERT_EQ(n->gates().size(), 1u);
    EXPECT_EQ(n->gates()[0].clock_pin, vertex(*n, "gate/A"));
    EXPECT_EQ(n->gates()[0].enable_pin, vertex(*n, "gate/B"));
    EXPECT_EQ(n->gates()[0].active, ClockGate::Active::high);

    const std::string data = R"(
module data (clk, en, q, out);
  input clk, en;
  output q, out;
  wire n1, ck;
  NOR2_X1 g (.A(clk), .B(en), .Z(ck));
  XOR2_X1 x (.A(clk), .B(en), .Z(n1));
  DFF_X1 r (.D(n1), .CK(ck), .Q(q));
  BUF_X1 o (.A(clk), .Z(out));
endmodule
)";
    Clocks d("data", data);
    d.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_transition 0.08 [get_ports en]"});
    n = d.network();
    EXPECT_TRUE(point(*n, "clk", "clk")->clock_path);
    EXPECT_FALSE(point(*n, "clk", "x/A")->clock_path);
    EXPECT_FALSE(point(*n, "clk", "r/D")->clock_path);
    EXPECT_FALSE(point(*n, "clk", "out")->clock_path);
    ASSERT_EQ(n->gates().size(), 1u);
    EXPECT_EQ(n->gates()[0].active, ClockGate::Active::low);
    // Slews are ideal on the clock's network only, not where it is data.
    const auto a = d.arrivals();
    EXPECT_EQ(a->delays_ptr()->slew(vertex(*n, "g/Z"), late, rise), 0.0);
    EXPECT_GT(a->delays_ptr()->slew(vertex(*n, "x/Z"), late, rise), 0.0);
}

TEST(ClockNetwork, VirtualClocks)
{
    Clocks f("chain");
    f.sdc({"create_clock -name v -period 2", "set_clock_latency -source 0.3 v", "set_clock_latency 0.2 v"});
    auto a = f.arrivals();
    EXPECT_TRUE(clock(a->network(), "v").is_virtual());
    EXPECT_TRUE(a->network().points(0).empty());
    expect_near(a->source_latency(0, 0, late, rise), 0.3 * ns);
    expect_near(clock(a->network(), "v").network_latency[late][rise], 0.2 * ns);
}

TEST(ClockNetwork, SameForAnyThreadCount)
{
    Clocks f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.5 [get_ports clk_b]",
           "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]", "set_propagated_clock [all_clocks]"});
    const auto first = f.arrivals();
    for (int threads : {1, 8})
    {
        sta::util::Executor executor(threads);
        le::ext::ReadView view = f.session.read();
        const auto network = ClockNetwork::build(view.root(), first->network().sdc_ptr(), first->network().graph_ptr(), &executor);
        const auto again = ClockArrivals::run(network, first->delays_ptr(), &executor);
        for (int c = 0; c < 3; ++c)
        {
            const auto points = network->points(c);
            ASSERT_EQ(points.size(), first->network().points(c).size());
            for (std::size_t p = 0; p < points.size(); ++p)
            {
                EXPECT_EQ(points[p].vertex, first->network().points(c)[p].vertex);
                for (int edge : {rise, fall})
                    if (points[p].reaches(edge, edge))
                    {
                        EXPECT_EQ(again->arrival(c, static_cast<int>(p), late, edge, edge), first->arrival(c, static_cast<int>(p), late, edge, edge));
                    }
            }
        }
    }
}

TEST(ClockNetwork, SdcQueries)
{
    Clocks f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.5 [get_ports clk_b]",
           "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    auto names = [&](const std::string &query) { return *f.run("get_object_name [" + query + "]"); };
    EXPECT_EQ(names("get_clocks -of_objects ckmux/Z"), "clk_a div2");
    EXPECT_EQ(names("get_clocks -of_objects clk_b"), "clk_b");
    EXPECT_EQ(names("get_clocks -of_objects mux_ck"), "clk_a div2");
    EXPECT_EQ(names("get_clocks -of_objects ra"), "clk_a");
    EXPECT_EQ(names("get_clocks -of_objects ra/D"), "");
    EXPECT_EQ(names("get_clocks -of_objects ckmux/Z -filter {period > 1.5}"), "div2");
    EXPECT_EQ(names("all_registers -clock clk_a"), "div ra rm");
    EXPECT_EQ(names("all_registers -clock clk_b -clock_pins"), "rb/CK");
    EXPECT_EQ(names("all_registers -rise_clock div2"), "rm");
    EXPECT_EQ(names("all_registers -fall_clock div2"), "");
    EXPECT_EQ(f.error("all_registers -clock clk_a -rise_clock clk_b"), "STA-SDC-007");

    Clocks t("tree", tree);
    t.sdc({"create_clock -name clk -period 10 [get_ports clk]"});
    EXPECT_EQ(*t.run("get_object_name [all_registers -rise_clock clk]"), "r1");
    EXPECT_EQ(*t.run("get_object_name [all_registers -fall_clock clk]"), "r2");
}

// Arrivals follow every kind of edit, and undo and redo of it.
TEST(ClockNetwork, FollowsEditsAndUndo)
{
    Clocks f("tree", tree);
    f.sdc({"create_clock -name clk -period 10 [get_ports clk]", "set_clock_latency 0.5 clk"});
    auto r1 = [&] { return at(*f.arrivals(), "clk", "r1/CK", late, rise, rise); };
    const double ideal = r1();
    expect_near(ideal, 0.5 * ns);

    f.sdc({"set_propagated_clock clk"});
    const double computed = r1();
    expect_near(computed, ckbuf_rise(0, ck_cap + inv_cap));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(r1(), ideal);
    ASSERT_TRUE(f.session.write().redo());
    EXPECT_EQ(r1(), computed);

    // A new value on an existing object.
    f.sdc({"set_clock_latency 0.5 clk"});
    {
        le::ext::WriteView view = f.session.write("latency");
        ASSERT_TRUE(view.update_sta_clock_latency(view.root().get_sta_mode_clock_latencies(f.mode).back(), {.value = 0.7 * ns}));
    }
    expect_near(r1(), 0.7 * ns);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(r1(), ideal);

    // A cell on the clock's way deleted: the clock ends before it.
    {
        le::ext::WriteView view = f.session.write("cut");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "i")));
    }
    EXPECT_FALSE(point(*f.network(), "clk", "r2/CK"));
    EXPECT_TRUE(point(*f.network(), "clk", "r1/CK"));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_TRUE(point(*f.network(), "clk", "r2/CK"));

    // The clock itself deleted.
    {
        le::ext::WriteView view = f.session.write("no clock");
        ASSERT_TRUE(view.delete_sta_clock(view.root().get_sta_mode_clocks(f.mode).front()));
    }
    EXPECT_TRUE(f.arrivals()->network().clocks().empty());
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(r1(), ideal);
}

// The cell a generated clock is defined on is deleted.
TEST(ClockNetwork, SourceNoLongerInTheDesign)
{
    Clocks f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]",
           "create_generated_clock -name div4 -source [get_pins div/CK] -master_clock div2 -divide_by 2 [get_pins ra/Q]", "set_propagated_clock [all_clocks]"});
    EXPECT_TRUE(point(*f.network(), "div2", "rm/CK"));
    EXPECT_EQ(f.reported("STA-SRC-010"), 0u);
    {
        le::ext::WriteView view = f.session.write("delete div");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "div")));
    }
    auto a = f.arrivals();
    ASSERT_TRUE(a);
    EXPECT_EQ(f.reported("STA-SRC-010"), 1u);
    const int div2 = a->network().clock("div2");
    ASSERT_GE(div2, 0);
    EXPECT_TRUE(a->network().points(div2).empty());
    EXPECT_EQ(a->source_latency(div2, 0, late, rise), 0.0);
    EXPECT_TRUE(point(a->network(), "clk_a", "rm/CK"));
    ASSERT_TRUE(f.session.write().undo());
    a = f.arrivals();
    EXPECT_GT(at(*a, "div2", "rm/CK", late, rise, rise), 0.0);
}

// A forced link makes a new graph with no database change: the delays must be
// that graph's, since clock arrivals look them up by its edges.
TEST(ClockNetwork, LinkedAgainWithoutAChange)
{
    Clocks f("tree", tree);
    f.sdc({"create_clock -name clk -period 10 [get_ports clk]", "set_propagated_clock clk"});
    const auto before = f.arrivals();
    {
        le::ext::ReadView view = f.session.read();
        ASSERT_TRUE(f.engine->link(view));
    }
    const auto after = f.arrivals();
    EXPECT_NE(&after->network().graph(), &before->network().graph());
    EXPECT_EQ(&after->network().graph(), &after->delays_ptr()->graph());
    EXPECT_EQ(at(*after, "clk", "r2/CK", late, rise, fall), at(*before, "clk", "r2/CK", late, rise, fall));
}

// Saved, and read into a new session with the library: the same arrivals.
TEST(ClockNetwork, SavedAndReopened)
{
    Clocks f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]",
           "set_propagated_clock clk_a", "set_clock_latency 0.2 [get_pins ckmux/Z] -clock div2", "set_sense -positive -clocks clk_a [get_pins ckmux/Z]",
           "set_clock_transition 0.05 div2"});
    const auto before = f.arrivals();
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_clocks_{}.led", getpid());
    ASSERT_TRUE(f.session.write().write_db(path.string()));

    le::Session reopened;
    le::StaScenarioId scenario;
    {
        le::ext::WriteView view = reopened.write("reopen");
        const auto read = view.read_db(path.string());
        std::filesystem::remove(path);
        ASSERT_TRUE(read) << read.error();
        const std::vector<std::string> libs{(sta::test::liberty_data_dir / "sta_tt_0p9v_nldm.lib").string()};
        ASSERT_TRUE(liberty::load_libraries(view, liberty::build_files(libs), libs));
        const le::Root &root = view.root();
        const auto top = root.get_design_by_name(root.get_library_by_name("d_multiclock"), "multiclock");
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(top)));
        scenario = (*sta::model::ensure_scenarios(view)).front();
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    le::ext::ReadView view = reopened.read();
    const auto after = sta::engine(ctx)->clock_arrivals(view, scenario);
    ASSERT_TRUE(after) << after.error().text;
    for (const char *name : {"clk_a", "div2"})
        for (const char *pin : {"div/CK", "ckmux/Z", "rm/CK", "ra/CK"})
            for (int mm : {early, late})
                for (int edge : {rise, fall})
                {
                    const auto *p = point(before->network(), name, pin), *q = point((*after)->network(), name, pin);
                    ASSERT_EQ(p != nullptr, q != nullptr) << name << " " << pin;
                    EXPECT_EQ(at(**after, name, pin, mm, edge, edge), at(*before, name, pin, mm, edge, edge)) << name << " " << pin;
                }
    EXPECT_GT(at(**after, "div2", "rm/CK", late, rise, rise), 0.2 * ns);
}
