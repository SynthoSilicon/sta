// Data arrivals (STA-061, plan §5.8.1, §5.8.3): hand values through cells and
// registers, tags, input delays and what they are relative to, port drives,
// clocks used as data, case analysis, ideal latencies, latches, unconstrained
// starts, serial == parallel, and everything a kept result follows. Expected
// delays come from the synthetic library's closed forms.

#include "search_fixture.hpp"

#include "model/analysis.hpp"
#include "search/arrivals.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace sta::test;

    struct Data : Clocks
    {
        using Clocks::Clocks;

        std::shared_ptr<const Arrivals> data()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->arrivals(view, scenario);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return result ? *result : nullptr;
        }

        std::string refused()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->arrivals(view, scenario);
            return result ? "" : result.error().id;
        }
    };

    // An arrival after its clock's edge, or -1 for none. An empty clock name is
    // "no clock".
    double at(const Arrivals &a, std::string_view clock, std::string_view pin, int mm, int rf, int edge = rise, bool as_data = false)
    {
        const ClockNetwork &n = a.clocks().network();
        const Tag tag{clock.empty() ? -1 : n.clock(clock), clock.empty() ? 0 : edge, as_data};
        EXPECT_TRUE(clock.empty() || tag.clock >= 0) << clock;
        const Arrival *found = a.find(vertex(n, pin), Arrivals::id(tag));
        return found && found->v[mm][rf] == found->v[mm][rf] ? found->v[mm][rf] : -1;
    }

    std::size_t tags(const Arrivals &a, std::string_view pin) { return a.at(vertex(a.clocks().network(), pin)).size(); }

    // An arrival and its slew (in the library's own terms) carried through a
    // cell's closed forms.
    struct Walk
    {
        double time = 0, slew = 0;
        Walk through(const Linear &delay, const Linear &transition, double load) const { return {time + delay(slew, load), transition(slew, load)}; }
    };
    // The worst of two arrivals: times and slews merge apart.
    Walk worst(const Walk &a, const Walk &b) { return {std::max(a.time, b.time), std::max(a.slew, b.slew)}; }
    Walk best(const Walk &a, const Walk &b) { return {std::min(a.time, b.time), std::min(a.slew, b.slew)}; }

    const Linear inv_rise_t{0.012, 0.105, 4.2}, inv_fall_t{0.01, 0.085, 3.2};
    const Linear inv2_rise{0.035, 0.25, 2.5}, inv2_fall{0.033, 0.2, 2.1}, inv2_rise_t{0.02, 0.125, 5.0}, inv2_fall_t{0.018, 0.105, 4.0};
    const Linear buf_rise{0.026, 0.22, 2.2}, buf_fall{0.024, 0.17, 1.8};
    const Linear nand_a_rise{0.035, 0.25, 2.5}, nand_a_fall{0.033, 0.2, 2.1}, nand_a_rise_t{0.02, 0.125, 5.0}, nand_a_fall_t{0.018, 0.105, 4.0};
    const Linear nand_b_rise{0.038, 0.26, 2.6}, nand_b_fall{0.036, 0.21, 2.2}, nand_b_rise_t{0.022, 0.13, 5.2}, nand_b_fall_t{0.02, 0.11, 4.2};
    const Linear aoi_a1_rise{0.047, 0.29, 2.9}, aoi_a1_fall{0.045, 0.24, 2.5}, aoi_b_rise{0.053, 0.31, 3.1}, aoi_b_fall{0.051, 0.26, 2.7};
    const Linear dffr_rise{0.09, 0.12, 2.2}, dffr_fall{0.08, 0.1, 1.8}, dff_rise_t{0.012, 0.05, 4.2}, dff_fall_t{0.01, 0.05, 3.2};
    const Linear latch_rise{0.07, 0.12, 2.1}, latch_fall{0.065, 0.1, 1.7};
    constexpr double nand_a = 0.0021 * pf, nand_b = 0.0023 * pf, aoi_a1 = 0.0021 * pf, aoi_b = 0.0023 * pf, flop_d = 0.0015 * pf, inv2_cap = 0.004 * pf, mux_cap = 0.002 * pf;

    const char *const clock_v = "create_clock -name v -period 10";

    // Two inputs into one gate.
    const char *const pair = R"(
module pair (a, b, z);
  input a, b;
  output z;
  NAND2_X1 g (.A(a), .B(b), .Z(z));
endmodule
)";

    // A clock to a flop, and through a buffer to an output.
    const char *const branch = R"(
module branch (clk, d, en, q, o);
  input clk, d, en;
  output q, o;
  wire b;
  DFF_X1 r (.D(d), .CK(clk), .Q(q));
  BUF_X1 u (.A(clk), .Z(b));
  NAND2_X1 g (.A(b), .B(en), .Z(o));
endmodule
)";
}

TEST(Arrivals, ThroughAChain)
{
    Data f("chain");
    f.sdc({clock_v, "set_input_delay 1 -clock v [get_ports in]"});
    const auto a = f.data();
    ASSERT_TRUE(a);
    for (int start : {rise, fall})
    {
        Walk w{1 * ns};
        int rf = start;
        const char *const outputs[] = {"u1/Z", "u2/Z", "u3/Z", "u4/Z"};
        const double loads[] = {inv_cap, inv2_cap, inv_cap, 0};
        for (int i = 0; i < 4; ++i)
        {
            rf = 1 - rf;
            const bool big = i == 2;
            w = rf == rise ? w.through(big ? inv2_rise : inv_rise, big ? inv2_rise_t : inv_rise_t, loads[i])
                           : w.through(big ? inv2_fall : inv_fall, big ? inv2_fall_t : inv_fall_t, loads[i]);
            for (int mm : {early, late})
                expect_near(at(*a, "v", outputs[i], mm, rf), w.time);
        }
        expect_near(at(*a, "v", "out", late, rf), w.time);
    }
    EXPECT_EQ(a->reached(), a->graph().vertices().size());
}

// An ideal clock's network latency starts the registers; the async reset's
// arrival stops at RN; a tie cell's input has no arrival.
TEST(Arrivals, RegisterToRegister)
{
    Data f("reg2reg");
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_clock_latency 0.5 clk", "set_input_delay 0.2 -clock clk [get_ports rst_n]"});
    const auto a = f.data();
    ASSERT_TRUE(a);
    const Walk start{0.5 * ns};
    const Walk q1r = start.through(dffr_rise, dff_rise_t, nand_a + aoi_b), q1f = start.through(dffr_fall, dff_fall_t, nand_a + aoi_b);
    const Walk q2r = start.through(dff_rise, dff_rise_t, nand_b), q2f = start.through(dff_fall, dff_fall_t, nand_b);
    expect_near(at(*a, "clk", "r1/Q", late, rise), q1r.time);
    expect_near(at(*a, "clk", "r2/Q", early, fall), q2f.time);
    for (int mm : {early, late})
    {
        auto pick = [&](const Walk &x, const Walk &y) { return mm == late ? worst(x, y) : best(x, y); };
        const Walk n1f = pick(q1r.through(nand_a_fall, nand_a_fall_t, aoi_a1), q2r.through(nand_b_fall, nand_b_fall_t, aoi_a1));
        const Walk n1r = pick(q1f.through(nand_a_rise, nand_a_rise_t, aoi_a1), q2f.through(nand_b_rise, nand_b_rise_t, aoi_a1));
        expect_near(at(*a, "clk", "g1/Z", mm, fall), n1f.time);
        expect_near(at(*a, "clk", "g1/Z", mm, rise), n1r.time);
        const auto end = [&](double x, double y) { return mm == late ? std::max(x, y) : std::min(x, y); };
        expect_near(at(*a, "clk", "r3/D", mm, rise), end(n1f.time + aoi_a1_rise(n1f.slew, flop_d), q1f.time + aoi_b_rise(q1f.slew, flop_d)));
        expect_near(at(*a, "clk", "r3/D", mm, fall), end(n1r.time + aoi_a1_fall(n1r.slew, flop_d), q1r.time + aoi_b_fall(q1r.slew, flop_d)));
    }
    // 0.2 after the clock at the port, with its network latency.
    expect_near(at(*a, "clk", "r1/RN", late, fall), 0.7 * ns);
    EXPECT_EQ(tags(*a, "g2/A2"), 0u);
    EXPECT_EQ(tags(*a, "r1/D"), 0u); // no input delay on a
    EXPECT_EQ(tags(*a, "r3/CK"), 0u);
}

TEST(Arrivals, PropagatedClocksLaunch)
{
    Data f("reg2reg");
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_propagated_clock clk", "set_clock_latency -source 0.3 clk"});
    const auto a = f.data();
    const Walk ck = Walk{0.3 * ns}.through(ckbuf_rise, ckbuf_rise_t, 3 * ck_cap);
    expect_near(at(*a, "clk", "r2/Q", late, rise), ck.time + dff_rise(ck.slew, nand_b));
}

TEST(Arrivals, TagsMergeOrStayApart)
{
    Data f("pair", pair);
    f.sdc({clock_v, "create_clock -name w -period 7", "set_input_delay 1 -clock v [get_ports a]", "set_input_delay 1.5 -clock v [get_ports b]"});
    auto a = f.data();
    // The same edge of one clock: one arrival, the worst of both.
    EXPECT_EQ(tags(*a, "z"), 1u);
    expect_near(at(*a, "v", "z", late, fall), 1.5 * ns + nand_b_fall(0, 0));
    expect_near(at(*a, "v", "z", early, fall), 1 * ns + nand_a_fall(0, 0));
    // Another edge, another clock and no clock each stay apart.
    f.sdc({"set_input_delay 1.5 -clock v -clock_fall [get_ports b]"});
    a = f.data();
    EXPECT_EQ(tags(*a, "z"), 2u);
    expect_near(at(*a, "v", "z", late, fall), 1 * ns + nand_a_fall(0, 0));
    expect_near(at(*a, "v", "z", late, fall, fall), 1.5 * ns + nand_b_fall(0, 0));
    f.sdc({"set_input_delay 2 -clock w -add_delay [get_ports b]", "set_input_delay 3 [get_ports a]"});
    a = f.data();
    EXPECT_EQ(tags(*a, "z"), 3u);
    EXPECT_EQ(at(*a, "v", "z", late, fall), -1);
    expect_near(at(*a, "w", "z", late, fall), 2 * ns + nand_b_fall(0, 0));
    expect_near(at(*a, "", "z", late, fall), 3 * ns + nand_a_fall(0, 0));
    const auto here = a->at(vertex(a->clocks().network(), "z"));
    EXPECT_TRUE(std::ranges::is_sorted(here, {}, &Arrival::tag));
    for (const Arrival &x : here)
        EXPECT_EQ(Arrivals::id(Arrivals::tag(x.tag)), x.tag);
}

TEST(Arrivals, InputDelayCases)
{
    Data f("pair", pair);
    f.sdc({clock_v, "set_input_delay -max -rise 1 -clock v [get_ports a]", "set_input_delay -max -fall 2 -clock v [get_ports a]",
           "set_input_delay -min 0.5 -clock v [get_ports a]", "set_input_delay -max 3 -clock v [get_ports b]"});
    const auto a = f.data();
    expect_near(at(*a, "v", "a", late, rise), 1 * ns);
    expect_near(at(*a, "v", "a", late, fall), 2 * ns);
    expect_near(at(*a, "v", "a", early, rise), 0.5 * ns);
    // No minimum given: nothing to time early.
    expect_near(at(*a, "v", "b", late, rise), 3 * ns);
    EXPECT_EQ(at(*a, "v", "b", early, rise), -1);
    expect_near(at(*a, "v", "z", early, fall), 0.5 * ns + nand_a_fall(0, 0));
}

TEST(Arrivals, InputDelayLatencies)
{
    Data f("reg2reg");
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_clock_latency -source -early 0.1 clk", "set_clock_latency -source -late 0.3 clk",
           "set_clock_latency 0.5 clk", "set_input_delay 1 -clock clk [get_ports a]"});
    auto a = f.data();
    expect_near(at(*a, "clk", "a", late, rise), 1.8 * ns);
    expect_near(at(*a, "clk", "a", early, rise), 1.6 * ns);
    f.sdc({"set_input_delay 1 -clock clk -source_latency_included [get_ports a]"});
    expect_near(at(*f.data(), "clk", "a", late, rise), 1.5 * ns);
    f.sdc({"set_input_delay 1 -clock clk -network_latency_included [get_ports a]"});
    expect_near(at(*f.data(), "clk", "a", late, rise), 1.3 * ns);
    f.sdc({"set_input_delay 1 -clock clk -network_latency_included -source_latency_included [get_ports a]"});
    expect_near(at(*f.data(), "clk", "a", late, rise), 1 * ns);
    // A propagated clock's network ends inside.
    f.sdc({"set_input_delay 1 -clock clk [get_ports a]", "set_propagated_clock clk"});
    expect_near(at(*f.data(), "clk", "a", late, rise), 1.3 * ns);
    // Relative to where the clock is at a pin.
    f.sdc({"set_input_delay 1 -clock clk -reference_pin [get_pins r1/CK] [get_ports a]"});
    expect_near(at(*f.data(), "clk", "a", late, rise), 1.3 * ns + ckbuf_rise(0, 3 * ck_cap));
}

TEST(Arrivals, InputDelaysThatCantBeTimed)
{
    Data f("reg2reg");
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "create_clock -name v -period 10", "set_input_delay 1 -clock v [get_ports b]"});
    EXPECT_EQ(f.refused(), "");
    // v doesn't get to r1/CK.
    f.sdc({"set_input_delay 1 -clock v -reference_pin [get_pins r1/CK] [get_ports b]"});
    EXPECT_EQ(f.refused(), "STA-SRC-015");
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(f.refused(), "");
    f.sdc({"set_input_delay 1 -reference_pin [get_pins r1/CK] [get_ports b]"});
    EXPECT_EQ(f.refused(), "STA-SRC-015");
    // The reference pin is deleted: an error, not a delay relative to 0.
    f.sdc({"set_input_delay 1 -clock clk -reference_pin [get_pins r1/CK] [get_ports b]"});
    EXPECT_EQ(f.refused(), "");
    {
        le::ext::WriteView view = f.session.write("delete");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "r1")));
    }
    EXPECT_EQ(f.refused(), "STA-SRC-015");
    ASSERT_TRUE(f.session.write().undo());
    f.sdc({"set_input_delay 1 -clock v [get_ports b]"});
    EXPECT_EQ(f.refused(), "");
    // Its clock is deleted.
    {
        le::ext::WriteView view = f.session.write("delete");
        ASSERT_TRUE(view.delete_sta_clock(view.root().get_sta_mode_clocks(f.mode).back()));
    }
    EXPECT_EQ(f.refused(), "STA-SRC-014");
}

// An input delay on an inner pin adds a start and keeps what arrives there;
// one on a clock's source does nothing.
TEST(Arrivals, InputDelaysInside)
{
    Data f("chain");
    f.sdc({clock_v, "create_clock -name w -period 5", "set_input_delay 1 -clock v [get_ports in]", "set_input_delay 2 -clock w [get_pins u2/Z]"});
    const auto a = f.data();
    EXPECT_EQ(tags(*a, "u1/Z"), 1u);
    EXPECT_EQ(tags(*a, "out"), 2u);
    expect_near(at(*a, "w", "u3/A", late, rise), 2 * ns);

    Data g("branch", branch);
    g.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_input_delay 1 -clock clk [get_ports {clk d}]"});
    const auto b = g.data();
    EXPECT_EQ(tags(*b, "clk"), 0u);
    expect_near(at(*b, "clk", "d", late, rise), 1 * ns);
    EXPECT_EQ(g.reported("STA-SRC-013"), 1u);
}

// A port's drive delays its arrivals; a drive set for one clock edge only
// those from it. Its -rise and -fall are one drive.
TEST(Arrivals, PortDrives)
{
    Data f("pair", pair);
    f.sdc({clock_v, "create_clock -name w -period 7", "set_input_delay 1 -clock v [get_ports a]", "set_input_delay 1 -clock w -add_delay [get_ports a]",
           "set_drive 0.1 [get_ports a]"});
    const double rc = 100.0 * nand_a;
    auto a = f.data();
    expect_near(at(*a, "v", "a", late, rise), 1 * ns + rc);
    expect_near(at(*a, "w", "a", late, rise), 1 * ns + rc);

    f.sdc({"set_driving_cell -lib_cell INV_X1 -clock w -rise [get_ports a]", "set_driving_cell -lib_cell BUF_X1 -clock w -fall [get_ports a]"});
    a = f.data();
    ASSERT_EQ(a->clocks().delays_ptr()->clock_drives().size(), 1u);
    expect_near(at(*a, "v", "a", late, rise), 1 * ns + rc);
    expect_near(at(*a, "w", "a", late, rise), 1 * ns + inv_rise(0, nand_a));
    expect_near(at(*a, "w", "a", late, fall), 1 * ns + buf_fall(0, nand_a));
}

// set_input_transition -clock: only where that clock's arrivals start.
TEST(Arrivals, ClockedInputTransition)
{
    Data f("pair", pair);
    f.sdc({clock_v, "create_clock -name w -period 7", "set_input_delay 1 -clock v [get_ports a]", "set_input_transition 0.08 -clock w [get_ports a]"});
    auto a = f.data();
    expect_near(at(*a, "v", "z", late, fall), 1 * ns + nand_a_fall(0, 0));
    f.sdc({"set_input_delay 1 -clock w -add_delay [get_ports a]"});
    a = f.data();
    // Slews aren't kept per clock: the worst of those used, late.
    expect_near(at(*a, "w", "z", late, fall), 1 * ns + nand_a_fall(0.06 * ns, 0));
    expect_near(at(*a, "w", "z", early, fall), 1 * ns + nand_a_fall(0, 0));
}

// A clock leaving its network is data: computed delays, its source latency, but
// no ideal network latency.
TEST(Arrivals, ClockUsedAsData)
{
    Data f("branch", branch);
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_clock_latency 0.5 clk", "set_clock_latency -source 0.3 clk"});
    auto a = f.data();
    expect_near(at(*a, "clk", "u/Z", late, rise, rise, true), 0.3 * ns + buf_rise(0, nand_a));
    expect_near(at(*a, "clk", "u/Z", late, fall, fall, true), 0.3 * ns + buf_fall(0, nand_a));
    EXPECT_EQ(at(*a, "clk", "u/Z", late, rise, fall, true), -1); // the falling edge falls
    EXPECT_GT(at(*a, "clk", "o", late, fall, rise, true), 0.3 * ns);
    EXPECT_EQ(tags(*a, "r/CK"), 0u);
    // The flop's own launch is another tag.
    expect_near(at(*a, "clk", "r/Q", late, rise), 0.8 * ns + dff_rise(0, 0));
    EXPECT_EQ(at(*a, "clk", "r/Q", late, rise, rise, true), -1);

    f.sdc({"set_sense -type data -stop_propagation -clocks clk [get_pins u/Z]"});
    a = f.data();
    EXPECT_EQ(tags(*a, "u/Z"), 0u);
    EXPECT_EQ(tags(*a, "o"), 0u);
    EXPECT_NE(at(*a, "clk", "r/Q", late, rise), -1);
    EXPECT_EQ(f.reported("STA-SRC-016"), 0u);
    // Where only launched data is, it stops nothing, and says so.
    f.sdc({"set_sense -type data -stop_propagation [get_pins r/Q]"});
    a = f.data();
    EXPECT_NE(at(*a, "clk", "q", late, rise), -1);
    EXPECT_EQ(f.reported("STA-SRC-016"), 1u);
    EXPECT_EQ(f.error("set_sense -type data -positive [get_pins u/Z]"), "STA-SDC-039");
    // The same rule for the object's own commands.
    le::ext::WriteView view = f.session.write("update");
    const auto id = view.root().get_sta_mode_clock_senses(f.mode).front();
    const auto updated = view.update_sta_clock_sense(id, {.sense = le::StaClockSenseKind::NEGATIVE});
    ASSERT_FALSE(updated);
    EXPECT_NE(updated.error().find("STA-SDC-039"), std::string::npos);
}

// A clock on a port that leads to no register.
TEST(Arrivals, ClockThatIsOnlyData)
{
    Data f("pair", pair);
    f.sdc({"create_clock -name c -period 5 [get_ports a]", "set_drive 0.1 [get_ports a]"});
    const auto a = f.data();
    const double rc = 100.0 * nand_a;
    expect_near(at(*a, "c", "a", late, rise, rise, true), rc);
    EXPECT_GT(at(*a, "c", "z", late, fall, rise, true), rc);
}

// A divider: its clock covers its output, which data doesn't leave.
TEST(Arrivals, GeneratedClockSource)
{
    Data f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    const auto a = f.data();
    EXPECT_EQ(at(*a, "clk_a", "div/Q", late, rise), -1);
    EXPECT_EQ(at(*a, "clk_a", "div/D", late, rise), -1);
    EXPECT_NE(at(*a, "div2", "div/D", late, rise, fall, true), -1);
    // rm is launched by both clocks through the mux.
    EXPECT_NE(at(*a, "clk_a", "rm/Q", late, rise), -1);
    EXPECT_NE(at(*a, "div2", "rm/Q", late, rise), -1);
    f.sdc({"set_case_analysis 0 [get_ports sel]"});
    const auto b = f.data();
    EXPECT_NE(at(*b, "clk_a", "rm/Q", late, rise), -1);
    EXPECT_EQ(at(*b, "div2", "rm/Q", late, rise), -1);
}

// A constant has no arrival, passes none on, and its slews count nowhere.
TEST(Arrivals, CaseAnalysis)
{
    Data f("pair", pair);
    f.sdc({clock_v, "set_input_delay 1 -clock v [get_ports {a b}]", "set_input_transition 0.08 [get_ports b]"});
    auto a = f.data();
    expect_near(at(*a, "v", "z", late, fall), 1 * ns + nand_b_fall(0.06 * ns, 0));
    f.sdc({"set_case_analysis 1 [get_ports b]"});
    a = f.data();
    EXPECT_EQ(tags(*a, "b"), 0u);
    expect_near(at(*a, "v", "z", late, fall), 1 * ns + nand_a_fall(0, 0));
    expect_near(a->clocks().delays_ptr()->slew(vertex(a->clocks().network(), "z"), late, fall), nand_a_fall_t(0, 0) / 0.6);
    f.sdc({"set_case_analysis 0 [get_ports b]"});
    EXPECT_EQ(tags(*f.data(), "z"), 0u);
    f.sdc({"set_case_analysis rising [get_ports b]", "set_case_analysis 1 [get_ports a]"});
    a = f.data();
    EXPECT_EQ(at(*a, "v", "b", late, fall), -1);
    expect_near(at(*a, "v", "z", late, fall), 1 * ns + nand_b_fall(0.06 * ns, 0));
    EXPECT_EQ(at(*a, "v", "z", late, rise), -1);
}

TEST(Arrivals, ClockSourceMadeConstant)
{
    Data f("reg2reg");
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_case_analysis 0 [get_ports clk]"});
    EXPECT_EQ(tags(*f.data(), "r1/Q"), 0u);
    EXPECT_EQ(f.reported("STA-SRC-012"), 1u);
}

TEST(Arrivals, IdealLatency)
{
    Data f("chain");
    f.sdc({clock_v, "set_input_delay 1 -clock v [get_ports in]", "set_ideal_latency 0.2 [get_pins u1/A]"});
    const double without = at(*f.data(), "v", "u1/A", late, rise);
    expect_near(without, 1 * ns);
    EXPECT_EQ(f.reported("STA-SRC-017"), 1u);
    f.sdc({"set_ideal_network [get_ports in]"});
    const auto a = f.data();
    expect_near(at(*a, "v", "u1/A", late, rise), 1.2 * ns);
    expect_near(at(*a, "v", "in", late, rise), 1 * ns);
    EXPECT_EQ(f.reported("STA-SRC-017"), 1u);
    // Two on the way add up (issue #132 is to check it in another timer).
    f.sdc({"set_ideal_latency 0.3 [get_ports in]"});
    const auto b = f.data();
    expect_near(at(*b, "v", "in", late, rise), 1.3 * ns);
    expect_near(at(*b, "v", "u1/A", late, rise), 1.5 * ns);
}

// Where the mode breaks a loop, arrivals go everywhere up to the disabled arc,
// also through the edge that was cut before.
TEST(Arrivals, LoopTheModeBreaks)
{
    Data f("loop");
    f.sdc({clock_v, "set_input_delay 1 -clock v [get_ports a]"});
    EXPECT_NE(at(*f.data(), "v", "out", late, rise), -1);
    f.sdc({"set_disable_timing -from B -to Z [get_cells g1]"});
    const auto a = f.data();
    EXPECT_EQ(a->reached(), a->graph().vertices().size());
    const Walk n1 = Walk{1 * ns}.through(nand_a_fall, nand_a_fall_t, 2 * inv_cap); // g2/A and ob/A
    expect_near(at(*a, "v", "g1/B", late, rise), n1.time + inv_rise(n1.slew, nand_b));
    expect_near(at(*a, "v", "out", late, fall), n1.time + buf_fall(n1.slew, 0));
}

// A latch launches when it opens. What passes through while it is open is
// STA-064's.
TEST(Arrivals, Latches)
{
    Data f("latchy");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]"});
    const auto a = f.data();
    // la opens as clk falls.
    expect_near(at(*a, "clk", "la/Q", late, rise, fall), latch_rise(0, inv_cap));
    EXPECT_EQ(at(*a, "clk", "la/Q", late, rise, rise), -1);
    expect_near(at(*a, "clk", "lb/Q", late, fall, rise), latch_fall(0, inv_cap));
    EXPECT_NE(at(*a, "clk", "la/D", late, rise, rise), -1);
}

// timing_report_unconstrained starts inputs with no input delay, and black
// boxes' outputs.
TEST(Arrivals, Unconstrained)
{
    Data f("boxed", R"(
module macro (a, z);
  input a;
  output z;
endmodule
module boxed (a, b, z);
  input a, b;
  output z;
  wire w;
  macro m (.a(a), .z(w));
  NAND2_X1 g (.A(w), .B(b), .Z(z));
endmodule
)");
    f.sdc({clock_v, "set_input_delay 1 -clock v [get_ports b]"});
    EXPECT_EQ(tags(*f.data(), "a"), 0u);
    EXPECT_EQ(tags(*f.data(), "z"), 1u);
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "timing_report_unconstrained", "true"));
    }
    const auto a = f.data();
    EXPECT_EQ(at(*a, "", "a", late, rise), 0.0);
    EXPECT_EQ(at(*a, "", "m/z", late, rise), 0.0);
    EXPECT_EQ(tags(*a, "b"), 1u);
    EXPECT_EQ(tags(*a, "z"), 2u);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(tags(*f.data(), "a"), 0u);
}

// timing_enable_preset_clear_arcs: off, a reset counts neither in when Q
// arrives nor in its slew; on, in both.
TEST(Arrivals, PresetAndClearArcs)
{
    const Linear clear_fall{0.06, 0.1, 1.9};
    const double load = nand_a + aoi_b, slow = 0.3 * ns; // 0.4 ns from 10 to 90 %
    Data f("reg2reg");
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_input_transition 0.4 [get_ports rst_n]"});
    auto option = [&](const char *value)
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "timing_enable_preset_clear_arcs", value));
    };
    // Q's arrival, and its slew in the library's terms.
    auto q = [&](int mm, int rf)
    {
        const auto a = f.data();
        return Walk{at(*a, "clk", "r1/Q", mm, rf), a->clocks().delays_ptr()->slew(vertex(a->clocks().network(), "r1/Q"), mm, rf) * 0.6};
    };
    auto expect = [&](int mm, int rf, double time, double slew)
    {
        const Walk w = q(mm, rf);
        expect_near(w.time, time);
        expect_near(w.slew, slew);
    };
    const double launched = dffr_fall(0, load), own = dff_fall_t(0, load), cleared = 0.2 * ns + clear_fall(slow, load), worse = dff_fall_t(slow, load);
    auto off = [&]
    {
        for (int mm : {early, late})
        {
            expect(mm, fall, launched, own);
            expect(mm, rise, dffr_rise(0, load), dff_rise_t(0, load));
        }
    };
    off();
    // A reset with no input delay has no arrival to pass on, but has a slew.
    option("true");
    expect(late, fall, launched, worse);
    expect(early, fall, launched, own);
    expect(late, rise, dffr_rise(0, load), dff_rise_t(0, load));
    f.sdc({"set_input_delay 0.2 -clock clk [get_ports rst_n]"});
    auto on = [&]
    {
        expect(late, fall, cleared, worse);
        expect(early, fall, launched, own);
        expect(late, rise, dffr_rise(0, load), dff_rise_t(0, load));
        // And on from there.
        expect_near(at(*f.data(), "clk", "g1/Z", late, rise), cleared + nand_a_rise(worse, aoi_a1));
    };
    on();
    option("false");
    off();
    ASSERT_TRUE(f.session.write().undo());
    on();
    ASSERT_TRUE(f.session.write().redo());
    off();
    ASSERT_TRUE(f.session.write().undo());
    // Not when the reset never switches.
    f.sdc({"set_case_analysis 1 [get_ports rst_n]"});
    off();
    ASSERT_TRUE(f.session.write().undo());

    // Saved with the design.
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_clears_{}.led", getpid());
    ASSERT_TRUE(f.session.write().write_db(path.string()));
    le::Session reopened;
    le::ext::WriteView view = reopened.write("reopen");
    const auto read = view.read_db(path.string());
    std::filesystem::remove(path);
    ASSERT_TRUE(read) << read.error();
    EXPECT_TRUE(sta::model::options(view.root()).timing_enable_preset_clear_arcs);
}

// A preset arc makes Q rise.
TEST(Arrivals, PresetArc)
{
    const std::string lib = R"(library (presets) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  lu_table_template (t) { variable_1 : total_output_net_capacitance; index_1 ("0.0, 1.0"); }
  cell (DFFS_T) {
    ff (IQ, IQN) { next_state : "D"; clocked_on : "CK"; preset : "!SN"; }
    pin (D) { direction : input; capacitance : 0.001; }
    pin (CK) { direction : input; capacitance : 0.001; clock : true; }
    pin (SN) { direction : input; capacitance : 0.001; }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CK"; timing_type : rising_edge; cell_rise (t) { values ("0.1, 0.2"); } cell_fall (t) { values ("0.1, 0.2"); }
        rise_transition (t) { values ("0.01, 0.02"); } fall_transition (t) { values ("0.01, 0.02"); } }
      timing () { related_pin : "SN"; timing_type : preset; timing_sense : negative_unate; cell_rise (t) { values ("0.4, 0.5"); }
        rise_transition (t) { values ("0.03, 0.04"); } }
    }
  }
})";
    Data f("preset", R"(
module DFFS_T (D, CK, SN, Q);
  input D, CK, SN;
  output Q;
endmodule
module preset (clk, d, sn, q);
  input clk, d, sn;
  output q;
  DFFS_T r (.D(d), .CK(clk), .SN(sn), .Q(q));
endmodule
)",
           {lib});
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_input_delay 1 -clock clk [get_ports sn]"});
    expect_near(at(*f.data(), "clk", "q", late, rise), 0.1 * ns);
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "timing_enable_preset_clear_arcs", "true"));
    }
    expect_near(at(*f.data(), "clk", "q", late, rise), 1.4 * ns);
    expect_near(at(*f.data(), "clk", "q", early, rise), 0.1 * ns);
    expect_near(at(*f.data(), "clk", "q", late, fall), 0.1 * ns);
}

// Wide enough for several chunks a level.
TEST(Arrivals, SameForAnyThreadCount)
{
    std::string ports, body;
    for (int i = 0; i < 300; ++i)
    {
        ports += std::format(", o{}", i);
        body += std::format("  wire q{0}, n{0};\n  DFF_X1 r{0} (.D(o{0}), .CK(clk), .Q(q{0}));\n  NAND2_X1 g{0} (.A(q{0}), .B({1}), .Z(n{0}));\n"
                            "  XOR2_X1 x{0} (.A(n{0}), .B(d), .Z(o{0}));\n",
                            i, i ? std::format("n{}", i / 2 == i ? 0 : i / 2) : "d");
    }
    std::string outs;
    for (int i = 0; i < 300; ++i)
        outs += std::format("  output o{};\n", i);
    Data f("wide", "module wide (clk, d" + ports + ");\n  input clk, d;\n" + outs + body + "endmodule\n");
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", clock_v, "set_input_delay 1 -clock v [get_ports d]", "set_input_transition 0.05 [get_ports d]",
           "set_propagated_clock clk"});
    const auto kept = f.data();
    ASSERT_TRUE(kept);
    EXPECT_GT(kept->reached(), 1500u);
    for (int threads : {1, 8})
    {
        sta::util::Executor executor(threads);
        le::ext::ReadView view = f.session.read();
        const auto again = Arrivals::run(view.root(), kept->clocks_ptr(), {}, &executor, nullptr);
        ASSERT_TRUE(again);
        for (sta::graph::VertexId v = 0; v < kept->graph().vertices().size(); ++v)
        {
            const auto a = kept->at(v), b = (*again)->at(v);
            ASSERT_EQ(a.size(), b.size());
            for (std::size_t i = 0; i < a.size(); ++i)
            {
                EXPECT_EQ(a[i].tag, b[i].tag);
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        EXPECT_TRUE(a[i].v[mm][rf] == b[i].v[mm][rf] || (a[i].v[mm][rf] != a[i].v[mm][rf] && b[i].v[mm][rf] != b[i].v[mm][rf]));
            }
        }
    }
}

// Read, change one thing the kept result depends on, read again; then undo it
// and read once more.
TEST(Arrivals, FollowsEachDependency)
{
    auto other = [](const char *delay)
    {
        std::string text = "library (other) {\n  time_unit : \"1ns\"; capacitive_load_unit (1, pf);\n"
                           "  lu_table_template (t) { variable_1 : total_output_net_capacitance; index_1 (\"0.0, 1.0\"); }\n";
        for (const char *cell : {"INV_X1", "INV_X2"})
            text += std::format("  cell ({0}) {{ pin (A) {{ direction : input; capacitance : 0.001; }}\n    pin (Z) {{ direction : output; function : \"!A\";\n"
                                "      timing () {{ related_pin : \"A\"; timing_sense : negative_unate; cell_rise (t) {{ values (\"{1}, {1}\"); }}\n"
                                "        cell_fall (t) {{ values (\"{1}, {1}\"); }} rise_transition (t) {{ values (\"0.1, 0.1\"); }} fall_transition (t) {{ values (\"0.1, 0.1\"); }} }} }} }}\n",
                                cell, delay);
        return text + "}\n";
    };
    Data f("chain", {}, {other("1.0")});
    f.sdc({clock_v, "set_input_delay 1 -clock v [get_ports in]"});
    {
        le::ext::WriteView view = f.session.write("corner");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{"sta_tt_0p9v"}}));
    }
    auto out = [&] { return at(*f.data(), "v", "out", late, rise); };
    const double base = out();
    EXPECT_EQ(f.data(), f.data()); // kept

    auto follows = [&](const char *what, auto change)
    {
        SCOPED_TRACE(what);
        change();
        const double changed = out();
        EXPECT_NE(changed, base);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(out(), base);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_EQ(out(), changed);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(out(), base);
    };
    auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    follows("another input delay", sdc("set_input_delay 2 -clock v -add_delay [get_ports in]"));
    follows("the input delay's own value",
            [&]
            {
                le::ext::WriteView view = f.session.write("value");
                ASSERT_TRUE(view.update_sta_io_delay(view.root().get_sta_mode_io_delays(f.mode).front(), {.value = 2 * ns}));
            });
    follows("clock latency", sdc("set_clock_latency 0.4 v"));
    follows("clock source latency", sdc("set_clock_latency -source 0.4 v"));
    follows("load", sdc("set_load 0.05 [get_ports out]"));
    follows("drive", sdc("set_drive 1 [get_ports in]"));
    follows("driving cell", sdc("set_driving_cell -lib_cell INV_X1 [get_ports in]"));
    follows("input transition", sdc("set_input_transition 0.05 [get_ports in]"));
    follows("ideal network", sdc("set_ideal_network [get_ports in]"));
    follows("case analysis", sdc("set_case_analysis 1 [get_pins u2/A]"));
    follows("disabled arc", sdc("set_disable_timing [get_cells u3]"));
    follows("the netlist",
            [&]
            {
                le::ext::WriteView view = f.session.write("cut");
                ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "u2")));
            });
    follows("the corner's libraries",
            [&]
            {
                le::ext::WriteView view = f.session.write("corner");
                ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{"other"}}));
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

    // The scenario's mode: another one has no input delay.
    {
        le::ext::WriteView view = f.session.write("mode");
        ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.mode = *sta::model::ensure_mode(view, "empty")}));
    }
    EXPECT_EQ(tags(*f.data(), "out"), 0u);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(out(), base);

    // A set_ideal_latency, which needs an ideal net.
    f.sdc({"set_ideal_network [get_ports in]"});
    const double ideal = out();
    f.sdc({"set_ideal_latency 0.3 [get_pins u1/A]"});
    expect_near(out(), ideal + 0.3 * ns);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(out(), ideal);
    ASSERT_TRUE(f.session.write().undo());

    // Parasitics.
    {
        std::shared_ptr<const sta::netlist::FlatNetlist> n;
        {
            le::ext::ReadView view = f.session.read();
            n = *f.engine->netlist(view);
        }
        le::ext::WriteView view = f.session.write("extract");
        const le::RcCornerId corner = *view.create_rc_corner({.name = "typ"});
        le::ext::ParasiticsBuilder rc;
        const std::uint32_t x = rc.add_node();
        rc.add_pin(x, n->pin_occurrence(n->find_pin("u1/Z")));
        rc.add_pin(x, n->pin_occurrence(n->find_pin("u2/A")));
        rc.add_capacitor(x, 0.02 * pf);
        ASSERT_TRUE(rc.create(view, corner, n->net_occurrence(n->find_net("n1")), "mock"));
    }
    const double extracted = out();
    EXPECT_GT(extracted, base);

    // The library's own data: read again with other delays.
    {
        le::ext::WriteView view = f.session.write("corner");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{"other"}}));
    }
    expect_near(out(), 5 * ns);
    {
        le::ext::WriteView view = f.session.write("library");
        std::vector<liberty::Result<liberty::BuildResult>> builds;
        builds.push_back(liberty::build_text(other("2.0"), "extra0.lib"));
        ASSERT_TRUE(liberty::load_libraries(view, std::move(builds), {"extra0.lib"}));
    }
    expect_near(out(), 9 * ns);

    // A forced link: a new graph with no database change.
    const auto before = f.data();
    {
        le::ext::ReadView view = f.session.read();
        ASSERT_TRUE(f.engine->link(view));
    }
    const auto after = f.data();
    EXPECT_NE(&after->graph(), &before->graph());
    expect_near(at(*after, "v", "out", late, rise), 9 * ns);
}

// The delay options, the RC corner, a set_ideal_transition and the clock itself.
TEST(Arrivals, FollowsDelaySettings)
{
    Data f("chain");
    f.sdc({clock_v, "set_input_delay 1 -clock v [get_ports in]", "set_input_transition 0.08 [get_ports in]"});
    {
        std::shared_ptr<const sta::netlist::FlatNetlist> n;
        {
            le::ext::ReadView view = f.session.read();
            n = *f.engine->netlist(view);
        }
        // n1 couples to n3 in both corners; "big" has more ground capacitance.
        le::ext::WriteView view = f.session.write("extract");
        for (const char *name : {"small", "big"})
        {
            const le::RcCornerId corner = *view.create_rc_corner({.name = name});
            le::ext::ParasiticsBuilder far, near;
            const std::uint32_t y = far.add_node(), x = near.add_node();
            far.add_pin(y, n->pin_occurrence(n->find_pin("u3/Z")));
            const auto other = far.create(view, corner, n->net_occurrence(n->find_net("n3")), "mock");
            ASSERT_TRUE(other);
            near.add_pin(x, n->pin_occurrence(n->find_pin("u1/Z")));
            near.add_pin(x, n->pin_occurrence(n->find_pin("u2/A")));
            near.add_capacitor(x, (std::string_view(name) == "big" ? 0.03 : 0.01) * pf);
            near.add_coupling(x, *other, y, 0.01 * pf);
            ASSERT_TRUE(near.create(view, corner, n->net_occurrence(n->find_net("n1")), "mock"));
        }
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.rc_corner_early = std::string("small")}));
    }
    auto out = [&] { return at(*f.data(), "v", "out", late, rise); };
    const double base = out();
    ASSERT_GT(base, 0);
    auto undone = [&]
    {
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(out(), base);
    };
    auto option = [&](const char *name, const char *value)
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, name, value));
    };
    for (const auto &[name, value] : {std::pair{"coupling_cap_factor", "2"}, {"transition_lower_pct", "20"}, {"transition_upper_pct", "80"}})
    {
        SCOPED_TRACE(name);
        option(name, value);
        EXPECT_GT(out(), base);
        undone();
    }
    {
        le::ext::WriteView view = f.session.write("rc corner");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.rc_corner_late = std::string("big")}));
    }
    EXPECT_GT(out(), base);
    undone();

    f.sdc({"set_ideal_network [get_ports in]"});
    const double ideal = at(*f.data(), "v", "u1/Z", late, rise);
    f.sdc({"set_ideal_transition 0.2 [get_ports in]"});
    EXPECT_GT(at(*f.data(), "v", "u1/Z", late, rise), ideal);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(at(*f.data(), "v", "u1/Z", late, rise), ideal);
    ASSERT_TRUE(f.session.write().undo());

    // Early and late have their own.
    {
        le::ext::WriteView view = f.session.write("early");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.rc_corner_early = std::string("big"), .rc_corner_late = std::string("small")}));
    }
    EXPECT_EQ(out(), base);
    EXPECT_GT(at(*f.data(), "v", "out", early, rise), base);

    // Three-state arcs.
    Data t("tristate");
    t.sdc({clock_v, "set_input_delay 1 -clock v [get_ports en_a]"});
    EXPECT_EQ(tags(*t.data(), "out"), 1u);
    {
        le::ext::WriteView view = t.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "timing_disable_tristate_arcs", "true"));
    }
    EXPECT_EQ(tags(*t.data(), "out"), 0u);
    ASSERT_TRUE(t.session.write().undo());
    EXPECT_EQ(tags(*t.data(), "out"), 1u);
}

// Another current design is timed instead, and the first again after it.
TEST(Arrivals, FollowsTheCurrentDesign)
{
    Data f("outer", R"(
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
    f.sdc({clock_v, "set_input_delay 1 -clock v [get_ports a]"});
    const auto outer = f.data();
    const double z = at(*outer, "v", "z", late, rise);
    EXPECT_NE(z, -1);
    auto current = [&](const char *design)
    {
        le::ext::WriteView view = f.session.write("current");
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_outer"), design))));
    };
    current("inner");
    const auto inner = f.data();
    EXPECT_EQ(inner->graph().vertices().size(), 4u);
    EXPECT_EQ(inner->reached(), 0u); // the delay is on outer's port
    current("outer");
    EXPECT_EQ(at(*f.data(), "v", "z", late, rise), z);
}

// Clock waveforms, senses and what a clock used as data follows.
TEST(Arrivals, FollowsItsClocks)
{
    Data f("branch", branch);
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_clock_latency 0.5 clk", "set_input_delay 1 -clock clk [get_ports en]"});
    auto q = [&] { return at(*f.data(), "clk", "q", late, rise); };
    const double base = q();
    f.sdc({"set_propagated_clock clk"});
    expect_near(q(), base - 0.5 * ns);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(q(), base);
    f.sdc({"set_clock_transition 0.1 clk"});
    EXPECT_GT(q(), base);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(q(), base);
    f.sdc({"set_sense -type data -stop_propagation [get_pins u/Z]"});
    EXPECT_EQ(tags(*f.data(), "u/Z"), 0u);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(tags(*f.data(), "u/Z"), 2u);
    f.sdc({"set_sense -type clock -stop_propagation [get_pins r/CK]"});
    EXPECT_EQ(tags(*f.data(), "q"), 0u);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(q(), base);
    // The clock moved to another port.
    f.sdc({"create_clock -name clk -period 5 [get_ports d]"});
    EXPECT_EQ(tags(*f.data(), "q"), 0u);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(q(), base);
}

// Saved, and read into a new session with the library: the same arrivals.
TEST(Arrivals, SavedAndReopened)
{
    Data f("branch", branch);
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_input_delay 1 -clock clk -reference_pin [get_pins r/CK] [get_ports d]",
           "set_input_delay 0.4 -clock clk -clock_fall [get_ports en]", "set_case_analysis rising [get_ports en]", "set_disable_timing -from A -to Z [get_cells g]",
           "set_driving_cell -lib_cell INV_X1 -clock clk [get_ports d]"});
    const auto before = f.data();
    ASSERT_TRUE(before);
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_arrivals_{}.led", getpid());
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
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_branch"), "branch"))));
        scenario = (*sta::model::ensure_scenarios(view)).front();
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    le::ext::ReadView view = reopened.read();
    const auto after = sta::engine(ctx)->arrivals(view, scenario);
    ASSERT_TRUE(after) << after.error().text;
    EXPECT_EQ((*after)->reached(), before->reached());
    for (const char *pin : {"d", "en", "q", "u/Z", "g/Z", "o"})
    {
        EXPECT_EQ(tags(**after, pin), tags(*before, pin)) << pin;
        for (int mm : {early, late})
            for (int rf : {rise, fall})
                for (int edge : {rise, fall})
                    for (bool as_data : {false, true})
                        EXPECT_EQ(at(**after, "clk", pin, mm, rf, edge, as_data), at(*before, "clk", pin, mm, rf, edge, as_data)) << pin;
    }
    EXPECT_GT(at(**after, "clk", "d", late, rise), 1 * ns);
}
