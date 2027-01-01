// Data through open latches (STA-064, plan §5.8.6): which opening data belongs
// to, the time a path borrows and the next one starts with, by hand; borrowing
// limits; loops of latches and deep pipelines; latches held open; exact paths
// against a listing of every path, of random designs too; the same for any thread
// count; and everything kept results follow.

#include "moment_library.hpp"
#include "path_listing.hpp"

#include "engine/engine.hpp"
#include "model/analysis.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <unistd.h>

namespace
{
    using namespace sta::test;

    constexpr std::size_t every = 1000000;
    // LATCH_X1 at slews of 0: D to Q, and setup.
    const Linear dq_rise{0.077, 0.39, 3.9}, dq_fall{0.075, 0.34, 3.5};
    constexpr double setup_rise = 0.035 * ns, setup_fall = 0.04 * ns;

    struct Latched : Paths
    {
        using Paths::Paths;

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(sta::model::set_option(view, name, value));
        }
        void undo(int times = 1)
        {
            for (int i = 0; i < times; ++i)
                ASSERT_TRUE(session.write().undo());
        }
        std::string message(std::string_view id)
        {
            std::string out;
            for (const std::string &line : engine->messages().take_output())
                if (line.contains(id))
                    out = line;
            return out;
        }
        std::vector<Check> checks(const char *pin, int mm, int rf = -1)
        {
            const Slacks &s = slacks();
            std::vector<Check> out;
            s.for_each_check(s.arrivals().graph().vertex(netlist->find_pin(pin)),
                             [&](const Check &c)
                             {
                                 if (c.mm == mm && (rf < 0 || c.rf == rf))
                                     out.push_back(c);
                             });
            return out;
        }
        // The only check there.
        Check check(const char *pin, int mm = late, int rf = rise)
        {
            const auto all = checks(pin, mm, rf);
            EXPECT_EQ(all.size(), 1u) << pin;
            return all.empty() ? Check{} : all.front();
        }
        // The latest arrival at a pin of data a clock's edge launched; unset for none.
        double latest(const char *pin, int edge, int rf, const char *clock = "clk")
        {
            const Arrivals &a = slacks().arrivals();
            const auto v = a.graph().vertex(netlist->find_pin(pin), true);
            double out = std::nan("");
            for (const Arrival &x : a.at(v))
                if (const Tag tag = Arrivals::tag(x.tag); tag.clock == a.clocks().network().clock(clock) && tag.edge == edge && is_set(x.v[late][rf]))
                    out = is_set(out) ? std::max(out, x.v[late][rf]) : x.v[late][rf];
            return out;
        }
        std::vector<TimingPath> paths(PathQuery q = {.max_paths = every, .nworst = every})
        {
            return find_paths(slacks(), q);
        }
        // The endpoints' slack and every path's.
        std::vector<double> see()
        {
            std::vector<double> out;
            for (const TimingPath &p : paths())
                out.insert(out.end(), {p.slack(), p.borrowed, p.check.arrival});
            for (const EndpointSlack &e : timed->endpoints())
                out.push_back(e.slack);
            return out;
        }
    };

    // An input, a latch open while clk is high, a flop and an output on the latch.
    const char *const one = R"(
module one (clk, d, q, y);
  input clk, d;
  output q, y;
  wire a;
  LATCH_X1 l (.D(d), .G(clk), .Q(a));
  DFF_X1 r (.D(a), .CK(clk), .Q(q));
  BUF_X1 b (.A(a), .Z(y));
endmodule
)";
    const char *const clk4 = "create_clock -name clk -period 4 [get_ports clk]";
}

// Data 3 after the falling edge at 2: at 5, 1 after the latch opened at 4.
TEST(Latches, BorrowsByHand)
{
    Latched f("one", one);
    f.sdc({clk4, "set_input_delay 3 -clock clk -clock_fall [get_ports d]"});
    const Check c = f.check("l/D");
    expect_near(c.relation, 4 * ns);
    expect_near(c.opens, 2 * ns);
    expect_near(c.borrowed(), 1 * ns);
    expect_near(c.slack(), 1 * ns - setup_rise);
    expect_near(f.check("l/D", late, fall).slack(), 1 * ns - setup_fall);
    // Then it is as late as it came, after the edge that opened the latch.
    const auto &delays = *f.timed->arrivals().clocks().delays_ptr();
    const double load = delays.load(f.timed->arrivals().graph().vertex(f.netlist->find_pin("l/Q"), true), late, rise);
    expect_near(f.latest("l/Q", rise, rise), 1 * ns + dq_rise(0, load));
    expect_near(f.latest("l/Q", rise, fall), 1 * ns + dq_fall(0, load));
    // The earliest still leaves as the latch opens.
    const auto hold = f.paths({.to = f.set({"r/D"}), .setup = false});
    ASSERT_EQ(hold.size(), 1u);
    EXPECT_EQ(hold.front().start, Fanin::Kind::launch);

    const auto found = f.paths({.to = f.set({"r/D"}), .hold = false});
    ASSERT_EQ(found.size(), 1u);
    const TimingPath &p = found.front();
    EXPECT_EQ(p.start, Fanin::Kind::borrow);
    expect_near(p.borrowed, 1 * ns);
    EXPECT_EQ(f.name(p.points.front().vertex), "l/D");
    EXPECT_EQ(f.name(p.points[1].vertex), "l/Q");
    expect_near(p.points.front().arrival, 1 * ns);
    ASSERT_FALSE(p.launch_clock.empty());
    EXPECT_EQ(f.name(p.launch_clock.back().vertex), "l/G");
    expect_near(p.check.relation, 4 * ns);

    // Before it opens, data waits; as it opens too.
    for (const char *delay : {"set_input_delay 1 -clock clk -clock_fall [get_ports d]", "set_input_delay 2 -clock clk -clock_fall [get_ports d]"})
    {
        f.sdc({delay});
        EXPECT_EQ(f.check("l/D").borrowed(), 0);
        for (const TimingPath &q : f.paths())
            EXPECT_NE(q.start, Fanin::Kind::borrow);
        f.undo();
    }
    // Too late: a violation, and the next path starts no later than the latch closes.
    f.sdc({"set_input_delay 7 -clock clk -clock_fall [get_ports d]"});
    expect_near(f.check("l/D").slack(), -3 * ns - setup_rise);
    expect_near(f.latest("l/Q", rise, rise), 2 * ns + dq_rise(0, load));
}

// Launched as the latch opens, or while it is open: the next opening.
TEST(Latches, TheNextOpening)
{
    Latched f("one", one);
    f.sdc({clk4, "set_input_delay 1 -clock clk [get_ports d]"});
    expect_near(f.check("l/D").relation, 6 * ns);
    expect_near(f.check("l/D").opens, 4 * ns);
    expect_near(f.check("l/D", early).relation, 2 * ns);
    EXPECT_EQ(f.check("l/D").borrowed(), 0);
    // A pulsed latch.
    f.sdc({"create_clock -name clk -period 4 -waveform {0 0.4} [get_ports clk]"});
    expect_near(f.check("l/D").relation, 4.4 * ns);
    expect_near(f.check("l/D", early).relation, 0.4 * ns);
    f.undo();
    // From another clock, 1 after the latch opened.
    f.sdc({"create_clock -name v -period 4 -waveform {1 3}", "set_input_delay 1 -clock v [get_ports d]"});
    expect_near(f.check("l/D").relation, 5 * ns);
    expect_near(f.check("l/D").opens, 3 * ns);
    expect_near(f.check("l/D", early).relation, 1 * ns);
}

// The clock's latency at the latch, early and late.
TEST(Latches, ClockLatency)
{
    Latched f("one", one);
    f.sdc({clk4, "set_input_delay 3 -clock clk -clock_fall -source_latency_included [get_ports d]", "set_clock_latency -source -early 0.1 clk",
           "set_clock_latency -source -late 0.3 clk"});
    const Check c = f.check("l/D");
    expect_near(c.opens, 2.1 * ns);
    expect_near(c.borrowed(), 0.9 * ns);
    expect_near(c.slack(), 1.1 * ns - setup_rise);
    const auto p = f.paths({.to = f.set({"r/D"}), .hold = false}).front();
    expect_near(p.borrowed, 0.9 * ns);
    expect_near(p.points.front().arrival, 1 * ns);
    expect_near(p.launch_clock.back().arrival, 0.1 * ns);
    // Never later than the latch closes, at the latest.
    f.sdc({"set_input_delay 9 -clock clk -clock_fall -source_latency_included [get_ports d]"});
    expect_near(f.paths({.to = f.set({"r/D"}), .hold = false}).front().points.front().arrival, 2.3 * ns);
}

TEST(Latches, BorrowingLimit)
{
    Latched f("one", one);
    f.sdc({clk4, "set_input_delay 3 -clock clk -clock_fall [get_ports d]"});
    const double next = f.latest("l/Q", rise, rise), free = f.check("l/D").slack();
    const auto slack = [&] { return f.check("l/D").slack(); };
    f.sdc({"set_max_time_borrow 0.7 [get_clocks clk]"});
    expect_near(slack(), -0.3 * ns);
    expect_near(f.check("l/D").limited, free + 0.3 * ns);
    // The next path has the time the data really came.
    expect_near(f.latest("l/Q", rise, rise), next);
    // A cell's wins over the clock's, a pin's over the cell's, whatever the order.
    f.sdc({"set_max_time_borrow 0.8 [get_pins l/D]"});
    expect_near(slack(), -0.2 * ns);
    f.sdc({"set_max_time_borrow 0.6 [get_cells l]"});
    expect_near(slack(), -0.2 * ns);
    f.undo(2);
    f.sdc({"set_max_time_borrow 0.6 [get_cells l]"});
    expect_near(slack(), -0.4 * ns);
    f.sdc({"set_max_time_borrow 0.9 [get_pins l/G]"});
    expect_near(slack(), -0.1 * ns);
    f.undo(3);
    // None at all; and one that is longer than the latch is open changes nothing.
    f.sdc({"set_max_time_borrow 0 [get_clocks clk]"});
    expect_near(slack(), -1 * ns);
    f.undo();
    f.sdc({"set_max_time_borrow 5 [get_clocks clk]"});
    EXPECT_EQ(slack(), free);
    EXPECT_EQ(f.check("l/D").limited, 0);
    EXPECT_EQ(f.message("STA-SRC-029"), "");
    f.sdc({"set_max_time_borrow 1 [get_cells {r l}]"});
    f.slacks();
    const std::string said = f.message("STA-SRC-029");
    EXPECT_TRUE(said.contains(": r")) << said;
    f.sdc({"set_max_time_borrow 1 [get_pins r/D]"});
    f.slacks();
    EXPECT_TRUE(f.message("STA-SRC-029").contains("r/D"));
}

// What shared clock pessimism gives back never moves a borrowing limit.
TEST(Latches, LimitAndSharedClockPath)
{
    Latched f("shared", R"(
module shared (clk, d, q);
  input clk, d;
  output q;
  wire k, n, a, b;
  CKBUF_X1 c (.A(clk), .Z(k));
  INV_X1 i (.A(k), .Z(n));
  DFF_X1 r (.D(d), .CK(k), .Q(a));
  BUF_X1 b1 (.A(a), .Z(b));
  LATCH_X1 l (.D(b), .G(n), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk", "set_timing_derate -late 1.5", "set_timing_derate -early 0.8",
           "set_output_delay 0 -clock clk [get_ports q]"});
    f.slacks();
    const auto worst = [&] { return f.paths({.to = f.set({"l/D"}), .hold = false}).front(); };
    const TimingPath free = worst();
    ASSERT_GT(free.check.credit, 0);
    const double most = free.check.required - free.check.credit - free.check.opens;
    // A limit a little above what is left without the credit: part of it counts.
    f.sdc({std::format("set_max_time_borrow {:.12f} [get_cells l]", (most + free.check.credit / 4) / ns).c_str()});
    const TimingPath part = worst();
    EXPECT_NEAR(part.check.credit, free.check.credit / 4, 1e-20);
    EXPECT_NEAR(part.check.required, part.check.opens + part.check.borrow_limit, 1e-20);
    f.undo();
    f.sdc({"set_max_time_borrow 0.01 [get_cells l]"});
    EXPECT_EQ(worst().check.credit, 0);
    expect_near(worst().check.required, worst().check.opens + 0.01 * ns);
    for (const EndpointSlack &e : f.slacks().endpoints())
        if (e.mm == late && f.name(e.endpoint) == "l/D")
        {
            expect_near(e.slack, worst().slack());
        }
}

// A path that starts with borrowed time gets nothing back; one the clock
// launches from the same latch does.
TEST(Latches, NoCreditForBorrowedTime)
{
    Latched f("latchy");
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_propagated_clock clk",
           "set_clock_latency -source -early 0.01 clk", "set_clock_latency -source -late 0.03 clk"});
    std::map<Fanin::Kind, double> most;
    for (const TimingPath &p : f.paths({.hold = false, .max_paths = every, .nworst = every}))
        most[p.start] = std::max(most[p.start], p.check.credit);
    ASSERT_TRUE(most.contains(Fanin::Kind::borrow));
    EXPECT_EQ(most[Fanin::Kind::borrow], 0);
    EXPECT_GT(most[Fanin::Kind::launch], 0);
}

// Exceptions and clock groups end at the latch, and what they take away
// doesn't go on.
TEST(Latches, Exceptions)
{
    Latched f("one", one);
    f.sdc({clk4, "set_input_delay 3 -clock clk -clock_fall [get_ports d]"});
    const auto borrows = [&]
    {
        for (const TimingPath &p : f.paths())
            if (p.start == Fanin::Kind::borrow)
                return p.borrowed;
        return 0.0;
    };
    expect_near(borrows(), 1 * ns);
    for (const char *command : {"set_false_path -to [get_pins l/D]", "set_false_path -from [get_ports d]", "set_false_path -from [get_clocks clk] -to [get_cells l]",
                                "set_multicycle_path 2 -to [get_pins l/D]", "set_false_path -from [get_pins l/G]", "set_false_path -from [get_pins l/Q]",
                                "set_false_path -from [get_cells l]"})
    {
        f.sdc({command});
        EXPECT_EQ(borrows(), 0) << command;
        f.undo();
    }
    // Not from the input on through the latch; and a delay to it only moves its check.
    f.sdc({"set_false_path -from [get_ports d] -to [get_pins r/D]"});
    expect_near(borrows(), 1 * ns);
    f.undo();
    f.sdc({"set_max_delay 1.5 -to [get_pins l/D]", "set_max_time_borrow 0.1 [get_clocks clk]"});
    expect_near(borrows(), 1 * ns);
    expect_near(f.check("l/D").slack(), -1.5 * ns - setup_rise);
    f.undo(2);
    // A delay without clock latency from the latch has the borrowed time.
    f.sdc({"set_clock_latency 0.5 clk", "set_input_delay 3 -clock clk -clock_fall -network_latency_included [get_ports d]", "set_max_delay 2 -ignore_clock_latency -from [get_pins l/G] -to [get_pins r/D]"});
    const auto p = f.paths({.to = f.set({"r/D"}), .hold = false}).front();
    EXPECT_EQ(p.start, Fanin::Kind::borrow);
    expect_near(p.borrowed, 0.5 * ns);
    expect_near(p.points.front().arrival, 0.5 * ns);
    f.undo(3);
    f.sdc({"create_clock -name v -period 4", "set_input_delay 1 -clock v [get_ports d]", "set_input_delay 3 -clock v -clock_fall -add_delay [get_ports d]"});
    expect_near(borrows(), 1 * ns);
    f.sdc({"set_clock_groups -asynchronous -group clk -group v"});
    EXPECT_EQ(borrows(), 0);
}

// -from the latch finds its paths with borrowed time too.
TEST(Latches, PathsFromALatch)
{
    Latched f("one", one);
    f.sdc({clk4, "set_input_delay 3 -clock clk -clock_fall [get_ports d]", "set_output_delay 0.1 -clock clk [get_ports y]"});
    f.slacks();
    const std::size_t all = f.paths({.hold = false, .max_paths = every, .nworst = every}).size();
    for (const char *pin : {"l/G", "l/Q"})
    {
        const auto found = f.paths({.from = f.set({pin}), .hold = false, .max_paths = every, .nworst = every});
        // All but the one into the latch, twice (rise and fall).
        EXPECT_EQ(found.size(), all - 2) << pin;
        EXPECT_TRUE(std::ranges::any_of(found, [](const TimingPath &p) { return p.start == Fanin::Kind::borrow; })) << pin;
    }
    PathQuery through{.hold = false, .max_paths = every, .nworst = every};
    through.through.push_back(f.set({"l/D"}));
    EXPECT_GT(f.paths(through).size(), 2u);
}

// A user may turn off the enable's own arc: data still goes through.
TEST(Latches, WithoutTheEnablesArc)
{
    Latched f("one", one);
    f.sdc({clk4, "set_input_delay 3 -clock clk -clock_fall [get_ports d]"});
    const double before = f.check("r/D").arrival;
    f.sdc({"set_disable_timing -from G -to Q [get_cells l]"});
    EXPECT_NEAR(f.check("r/D").arrival, before, 1e-20);
    // Nor any place left for data that doesn't come.
    f.sdc({"set_input_delay 1 -clock clk -clock_fall [get_ports d]"});
    EXPECT_TRUE(f.checks("r/D", late).empty());
    EXPECT_TRUE(f.timed->arrivals().at(f.timed->arrivals().graph().vertex(f.netlist->find_pin("l/Q"), true)).empty());
    f.undo(2);
    // With D to Q off it waits, whenever it comes.
    f.sdc({"set_disable_timing -from D -to Q [get_cells l]"});
    for (const TimingPath &p : f.paths())
        EXPECT_NE(p.start, Fanin::Kind::borrow);
}

// Held open by a constant, a latch is a buffer.
TEST(Latches, HeldOpen)
{
    Latched f("open", R"(
module open (clk, en, d, q);
  input clk, en, d;
  output q;
  wire a, b;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  LATCH_X1 l (.D(a), .G(en), .Q(b));
  DFF_X1 r2 (.D(b), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({clk4, "set_case_analysis 1 [get_ports en]"});
    f.slacks();
    const auto p = f.paths({.to = f.set({"r2/D"}), .hold = false});
    ASSERT_EQ(p.size(), 1u);
    std::vector<std::string> pins;
    for (const PathPoint &x : p.front().points)
        pins.push_back(f.name(x.vertex));
    EXPECT_EQ(pins, (std::vector<std::string>{"r1/CK", "r1/Q", "l/D", "l/Q", "r2/D"}));
    expect_near(p.front().check.relation, 4 * ns);
    EXPECT_FALSE(f.paths({.to = f.set({"r2/D"}), .setup = false}).empty());
    EXPECT_TRUE(f.checks("l/D", late).empty());
    // Nothing is borrowed there, so a limit has no effect.
    f.sdc({"set_max_time_borrow 1 [get_cells l]"});
    f.slacks();
    EXPECT_TRUE(f.message("STA-SRC-029").contains(": l"));
    f.undo();
    f.sdc({"set_case_analysis 0 [get_ports en]"});
    EXPECT_TRUE(f.paths({.to = f.set({"r2/D"}), .hold = false}).empty());
    f.undo(2);
    EXPECT_TRUE(f.paths({.to = f.set({"r2/D"}), .hold = false}).empty());
}

namespace
{
    // A ring of two latches on opposite phases, with a way in to each.
    const char *const ring = R"(
module ring (clk, d, e, q);
  input clk, d, e;
  output q;
  wire n, a, b, x, y;
  INV_X1 c (.A(clk), .Z(n));
  NAND2_X1 g (.A(d), .B(b), .Z(x));
  LATCH_X1 la (.D(x), .G(clk), .Q(a));
  NAND2_X1 u (.A(a), .B(e), .Z(y));
  LATCH_X1 lb (.D(y), .G(n), .Q(b));
  DFF_X1 r (.D(b), .CK(clk), .Q(q));
endmodule
)";
}

TEST(Latches, LoopSettles)
{
    // Data comes late into la; each time round there is time to spare.
    Latched f("ring", ring);
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_input_delay 1.9 -clock clk -clock_fall [get_ports d]"});
    const auto comes = [&](const char *pin)
    {
        double out = 0;
        for (const Check &c : f.checks(pin, late))
            out = std::max(out, c.borrowed());
        return out;
    };
    EXPECT_GT(comes("la/D"), 0.9 * ns);
    EXPECT_GT(comes("lb/D"), 0);
    EXPECT_LT(comes("lb/D"), comes("la/D"));
    EXPECT_EQ(f.message("STA-SRC-028"), "");
    // With no time to spare it gets later until the latches close.
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.12 -clock clk -clock_fall [get_ports d]"});
    f.option("latch_max_iterations", "1000");
    const std::vector<double> settled = f.see();
    EXPECT_EQ(f.message("STA-SRC-028"), "");
    EXPECT_LT(f.timed->summary(late).worst, 0);
    // Stopped sooner, it is never better than that.
    f.option("latch_max_iterations", "1");
    f.slacks();
    const std::string said = f.message("STA-SRC-028");
    EXPECT_TRUE(said.contains("after 1 passes") && said.contains("la/D")) << said;
    const double stopped = f.timed->summary(late).worst;
    f.undo();
    EXPECT_LE(stopped, f.slacks().summary(late).worst + 1e-20);
    EXPECT_TRUE(f.see() == settled);
}

namespace
{
    // Latches in a row on alternating phases, with inverters between.
    std::string row(int latches)
    {
        std::string out = "module row (clk, d, q);\n  input clk, d;\n  output q;\n  wire n, w0;\n  INV_X1 c (.A(clk), .Z(n));\n  BUF_X1 b (.A(d), .Z(w0));\n";
        for (int i = 0; i < latches; ++i)
            out += std::format("  wire l{0}, w{1};\n  LATCH_X1 la{0} (.D(w{0}), .G({2}), .Q(l{0}));\n  INV_X1 i{0} (.A(l{0}), .Z(w{1}));\n", i, i + 1, i % 2 ? "n" : "clk");
        return out + std::format("  DFF_X1 r (.D(w{}), .CK(clk), .Q(q));\nendmodule\n", latches);
    }
}

// Only loops count against latch_max_iterations.
TEST(Latches, DeepPipeline)
{
    Latched f("row", row(24));
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.12 -clock clk -clock_fall [get_ports d]"});
    f.option("latch_max_iterations", "1");
    f.slacks();
    EXPECT_EQ(f.message("STA-SRC-028"), "");
    // Each latch's data comes as late as the one before it says.
    std::size_t borrowing = 0;
    const Arrivals &a = f.timed->arrivals();
    for (int i = 0; i < 23; ++i)
    {
        const std::string from = std::format("la{}/D", i), to = std::format("la{}/D", i + 1);
        for (int rf : {rise, fall})
        {
            const auto comes = f.through_latch(a.graph().vertex(f.netlist->find_pin(from)), rf, {.clock = 0, .edge = i % 2 ? fall : rise});
            borrowing += comes.second > 0;
        }
        if (i > 5)
            break; // the listing goes back through every latch before
    }
    EXPECT_GT(borrowing, 4u);
    EXPECT_GT(f.check("la23/D", late, rise).borrowed() + f.check("la23/D", late, fall).borrowed(), 0);
}

namespace
{
    void compare(Latched &f, const std::string &what, std::size_t &borrowed)
    {
        SCOPED_TRACE(what);
        f.slacks();
        std::vector<Whole> all = f.all();
        std::ranges::stable_sort(all, {}, [](const Whole &w) { return std::tuple(w.check.mm == early, w.check.group, w.slack()); });
        const auto found = f.paths();
        ASSERT_EQ(found.size(), all.size());
        std::map<decltype(all.front().key()), const Whole *> known;
        for (const Whole &w : all)
            known[w.key()] = &w;
        for (std::size_t i = 0; i < found.size(); ++i)
        {
            const TimingPath &p = found[i];
            EXPECT_NEAR(p.slack(), all[i].slack(), 1e-20);
            Whole w;
            w.check = p.check;
            for (const PathPoint &x : p.points)
                w.points.push_back({x.vertex, x.rf, x.edge});
            const auto it = known.find(w.key());
            ASSERT_NE(it, known.end()) << i;
            EXPECT_NEAR(it->second->slack(), p.slack(), 1e-20);
            EXPECT_NEAR(it->second->borrowed, p.borrowed, 1e-20);
            borrowed += p.borrowed > 0;
            known.erase(it);
        }
        // The endpoints' slack is their worst path's when that is violated, and
        // never above it.
        for (const EndpointSlack &e : f.timed->endpoints())
        {
            double worst = std::numeric_limits<double>::infinity();
            for (const Whole &w : all)
                if (w.check.endpoint == e.endpoint && w.check.mm == e.mm && w.check.group == e.group)
                    worst = std::min(worst, w.slack());
            EXPECT_LE(e.slack, worst + 1e-20) << f.name(e.endpoint);
            if (worst < 0)
            {
                EXPECT_NEAR(e.slack, worst, 1e-20) << f.name(e.endpoint);
            }
        }
    }
}

// Random pipelines of latches and flops on two clocks, against the listing.
TEST(Latches, EveryPathOfRandomDesigns)
{
    std::mt19937 random(38);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    std::size_t borrowed = 0;
    for (int round = 0; round < 360; ++round)
    {
        const std::string name = std::format("rand{}", round);
        std::string body = "  wire kn, k2n, kb;\n  CKBUF_X1 cb (.A(ck), .Z(kb));\n  INV_X1 cn (.A(kb), .Z(kn));\n  INV_X1 c2n (.A(c2), .Z(k2n));\n";
        std::vector<std::string> nets{"d0", "d1"};
        for (int stage = 0; stage < 4; ++stage)
        {
            std::vector<std::string> next;
            for (int i = 0; i < 2; ++i)
            {
                const std::string id = std::format("{}_{}", stage, i);
                const char *clock = std::vector{"kb", "kn", "ck", "k2n", "c2"}[static_cast<std::size_t>(pick(5))];
                body += std::format("  wire x{0}, y{0};\n  NAND2_X1 g{0} (.A({1}), .B({2}), .Z(x{0}));\n", id, nets[static_cast<std::size_t>(pick(2))],
                                    nets[static_cast<std::size_t>(pick(2))]);
                body += pick(4) ? std::format("  LATCH_X1 s{0} (.D(x{0}), .G({1}), .Q(y{0}));\n", id, clock)
                                : std::format("  DFF_X1 s{0} (.D(x{0}), .CK({1}), .Q(y{0}));\n", id, clock);
                next.push_back("y" + id);
            }
            nets = next;
        }
        Latched f(name, std::format("module {} (ck, c2, d0, d1, q);\n  input ck, c2, d0, d1;\n  output q;\n{}  BUF_X1 o (.A({}), .Z(q));\nendmodule\n", name, body, nets[0]),
                  round >= 240 ? std::vector{with_moments(standard_library(), 0.15)} : std::vector<std::string>{});
        const double period = 0.2 + 0.05 * pick(6);
        f.sdc({std::format("create_clock -name a -period {} [get_ports ck]", period).c_str(),
               std::format("create_clock -name b -period {} -waveform {{{} {}}} [get_ports c2]", period * (1 + pick(2)), 0.1, 0.1 + period / 2).c_str(),
               std::format("set_input_delay {} -clock a [get_ports d0]", 0.05 * pick(8)).c_str(),
               std::format("set_input_delay {} -clock b -clock_fall [get_ports d1]", 0.05 * pick(8)).c_str(), "set_output_delay 0.05 -clock a [get_ports q]"});
        if (pick(2))
            f.sdc({"set_propagated_clock [all_clocks]", "set_timing_derate -late 1.1", "set_timing_derate -early 0.9"});
        if (pick(2))
            f.sdc({"set_clock_latency -source -early 0.02 a", "set_clock_latency -source -late 0.05 a"});
        if (round >= 120)
            f.vary_all();
        compare(f, name, borrowed);
        if (testing::Test::HasFatalFailure())
            return;
    }
    EXPECT_GT(borrowed, 1000u);
}

namespace
{
    // Many latches, in loops too.
    std::string tangle(int n)
    {
        std::string ports, body = "  wire n;\n  INV_X1 c (.A(clk), .Z(n));\n";
        for (int i = 0; i < n; ++i)
            body += std::format("  wire x{0}, y{0};\n  NAND2_X1 g{0} (.A({1}), .B(y{2}), .Z(x{0}));\n  LATCH_X1 l{0} (.D(x{0}), .G({3}), .Q(y{0}));\n", i,
                                i ? std::format("y{}", i / 2) : "d", (i * 7 + 3) % n, i % 2 ? "n" : "clk");
        return std::format("module tangle (clk, d, q);\n  input clk, d;\n  output q;\n{}  BUF_X1 b (.A(y{}), .Z(q));\nendmodule\n", body, n - 1);
    }

    // Rings of two latches side by side: enough at one level for several threads.
    std::string rings(int n)
    {
        std::string body = "  wire n;\n  INV_X1 c (.A(clk), .Z(n));\n";
        for (int i = 0; i < n; ++i)
            body += std::format("  wire x{0}, y{0}, z{0}, w{0};\n  NAND2_X1 g{0} (.A({1}), .B(w{0}), .Z(x{0}));\n  LATCH_X1 a{0} (.D(x{0}), .G(clk), .Q(y{0}));\n"
                                "  NAND2_X1 h{0} (.A(y{0}), .B(y{2}), .Z(z{0}));\n  LATCH_X1 b{0} (.D(z{0}), .G(n), .Q(w{0}));\n",
                                i, i % 3 ? "d" : "d2", i - i % 2);
        return std::format("module rings (clk, d, d2, q);\n  input clk, d, d2;\n  output q;\n{}  BUF_X1 b (.A(w0), .Z(q));\nendmodule\n", body);
    }

    void same_for_any_thread_count(Latched &f)
    {
        f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.12 -clock clk -clock_fall [get_ports d*]"});
        const Arrivals &kept = f.slacks().arrivals();
        std::size_t borrowing = 0;
        for (const EndpointSlack &e : f.timed->endpoints())
            f.timed->for_each_check(e.endpoint, [&](const Check &c) { borrowing += c.borrowed() > 0; });
        EXPECT_GT(borrowing, 100u);
        for (int threads : {1, 8})
            for (int passes : {1, 10})
            {
                sta::util::Executor executor(threads);
                le::ext::ReadView view = f.session.read();
                const auto again = Arrivals::run(view.root(), kept.clocks_ptr(), {.latch_passes = passes}, &executor, nullptr);
                const auto serial = Arrivals::run(view.root(), kept.clocks_ptr(), {.latch_passes = passes}, nullptr, nullptr);
                ASSERT_TRUE(again && serial);
                for (VertexId v = 0; v < kept.graph().vertices().size(); ++v)
                {
                    const auto a = (*again)->at(v), b = (*serial)->at(v);
                    ASSERT_EQ(a.size(), b.size());
                    for (std::size_t i = 0; i < a.size(); ++i)
                        for (int rf : {rise, fall})
                        {
                            ASSERT_EQ(a[i].tag, b[i].tag);
                            ASSERT_TRUE(a[i].v[late][rf] == b[i].v[late][rf] || (!is_set(a[i].v[late][rf]) && !is_set(b[i].v[late][rf])));
                            if (is_set(a[i].v[late][rf]))
                            {
                                // Settled or not, never earlier than what gets there.
                                double worst = -1;
                                (*again)->for_each_fanin(v,
                                                         [&](const Fanin &x)
                                                         {
                                                             if (x.tag == a[i].tag)
                                                                 worst = std::max(worst, x.before + x.delay);
                                                         },
                                                         late, rf);
                                ASSERT_NEAR(a[i].v[late][rf], worst, 2e-18);
                            }
                        }
                }
            }
    }
}

TEST(Latches, SameForAnyThreadCount)
{
    Latched deep("tangle", tangle(700)), wide("rings", rings(300));
    same_for_any_thread_count(deep);
    same_for_any_thread_count(wide);
}

// Read, change one thing the kept results depend on, read again; then undo it,
// redo it and undo it.
TEST(Latches, FollowsEachDependency)
{
    Latched f("ring", ring);
    // lb's data from e goes round to la, later than d's: a second pass.
    f.sdc({"create_clock -name clk -period 0.3 [get_ports clk]", "create_clock -name v -period 0.6", "set_input_delay 0.25 -clock clk [get_ports e]", "set_input_delay 0.16 -clock clk -clock_fall [get_ports d]",
           "set_input_delay 0.05 -clock v -add_delay [get_ports d]"});
    const std::vector<double> base = f.see();
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = f.see();
        EXPECT_FALSE(changed == base);
        f.undo();
        EXPECT_TRUE(f.see() == base);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_TRUE(f.see() == changed);
        f.undo();
        EXPECT_TRUE(f.see() == base);
    };
    const auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    follows("latch_max_iterations", [&] { f.option("latch_max_iterations", "1"); });
    follows("clock groups", sdc("set_clock_groups -asynchronous -group clk -group v"));
    follows("a multicycle to a latch", sdc("set_multicycle_path 2 -to [get_pins la/D]"));
    follows("a false path to a latch", sdc("set_false_path -to [get_pins lb/D]"));
    follows("a borrowing limit on a clock", sdc("set_max_time_borrow 0.05 [get_clocks clk]"));
    follows("a borrowing limit on a cell", sdc("set_max_time_borrow 0.05 [get_cells la]"));
    follows("a borrowing limit on a pin", sdc("set_max_time_borrow 0.05 [get_pins lb/D]"));
    follows("the clock", sdc("create_clock -name clk -period 0.35 [get_ports clk]"));
    follows("the clock's latency", sdc("set_clock_latency -source -late 0.02 clk"));
    follows("the input delay", sdc("set_input_delay 0.18 -clock clk -clock_fall [get_ports d]"));
    follows("the latch's delay", sdc("set_timing_derate -late 1.1 [get_cells la]"));
    follows("a disabled arc", sdc("set_disable_timing -from D -to Q [get_cells la]"));
    follows("a constant enable", sdc("set_case_analysis 1 [get_pins lb/G]"));
}

// Too few edges to find the clocks' common period changes which opening is nearest.
TEST(Latches, FollowsTheEdgeLimit)
{
    Latched f("one", one);
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]", "create_clock -name v -period 3", "set_input_delay 2 -clock v [get_ports d]"});
    const std::vector<double> base = f.see();
    f.option("clock_lcm_limit", "2");
    const std::vector<double> changed = f.see();
    EXPECT_FALSE(changed == base);
    f.undo();
    EXPECT_TRUE(f.see() == base);
}

// Saved, and read into a new session with the library: the same slack, with
// the loop stopped as early and the same limits.
TEST(Latches, SavedAndReopened)
{
    Latched f("ring", ring);
    f.sdc({"create_clock -name clk -period 0.3 [get_ports clk]", "set_input_delay 0.25 -clock clk [get_ports e]", "set_input_delay 0.16 -clock clk -clock_fall [get_ports d]",
           "set_max_time_borrow 0.05 [get_pins lb/D]", "set_max_time_borrow 0.02 [get_cells la]", "set_max_time_borrow 0.01 [get_clocks clk]"});
    f.option("latch_max_iterations", "1");
    const auto look = [](const Slacks &s)
    {
        std::vector<double> out;
        for (const TimingPath &p : find_paths(s, {.max_paths = every, .nworst = every}))
            out.insert(out.end(), {p.slack(), p.borrowed, p.check.limited});
        return out;
    };
    const std::vector<double> before = look(f.slacks());
    EXPECT_TRUE(f.message("STA-SRC-028").contains("after 1 passes"));
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_latches_{}.led", getpid());
    ASSERT_TRUE(f.session.write().write_db(path.string()));

    le::Session reopened;
    le::StaScenarioId scenario;
    {
        le::ext::WriteView view = reopened.write("reopen");
        const auto read = view.read_db(path.string());
        std::filesystem::remove(path);
        ASSERT_TRUE(read) << read.error();
        const std::vector<std::string> libs{(liberty_data_dir / "sta_tt_0p9v_nldm.lib").string()};
        ASSERT_TRUE(le::liberty::load_libraries(view, le::liberty::build_files(libs), libs));
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_ring"), "ring"))));
        scenario = (*sta::model::ensure_scenarios(view)).front();
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    le::ext::ReadView view = reopened.read();
    const auto after = sta::engine(ctx)->slacks(view, scenario);
    ASSERT_TRUE(after) << after.error().text;
    EXPECT_TRUE(look(**after) == before);
}

// 69,000 cells between flops or latches, without borrowing, with it and in a
// loop: STA_BENCH=1 to run it.
TEST(Latches, BenchManyLatches)
{
    if (!std::getenv("STA_BENCH"))
        GTEST_SKIP() << "a benchmark: set STA_BENCH=1";
    constexpr int bits = 128, stages = 60;
    const auto design = [&](const std::string &name, const char *cell, bool loop)
    {
        std::string body = "  wire n;\n  INV_X1 cn (.A(clk), .Z(n));\n";
        for (int s = 0; s <= stages; ++s)
            for (int b = 0; b < bits; ++b)
            {
                body += std::format("  wire s{}_{};\n", s, b);
                for (int l = 0; s < stages && l < 8; ++l)
                    body += std::format("  wire n{}_{}_{};\n", s, l, b);
            }
        for (int b = 0; b < bits; ++b)
            body += loop ? std::format("  NAND2_X1 i{0} (.A(d), .B(s{1}_{0}), .Z(s0_{0}));\n", b, stages) : std::format("  BUF_X1 i{0} (.A(d), .Z(s0_{0}));\n", b);
        const bool latch = std::string_view(cell) == "LATCH_X1";
        for (int s = 0; s < stages; ++s)
            for (int b = 0; b < bits; ++b)
            {
                body += std::format("  {0} r{1}_{2} (.D(s{1}_{2}), .{3}({4}), .Q(n{1}_0_{2}));\n", cell, s, b, latch ? "G" : "CK", latch && s % 2 ? "n" : "clk");
                for (int l = 0; l < 8; ++l)
                    body += std::format("  NAND2_X1 g{0}_{1}_{2} (.A(n{0}_{1}_{2}), .B(n{0}_{1}_{3}), .Z({4}));\n", s, l, b, (b + (1 << (l % 7))) % bits,
                                        l == 7 ? std::format("s{}_{}", s + 1, b) : std::format("n{}_{}_{}", s, l + 1, b));
            }
        return "module " + name + " (clk, d, q);\n  input clk, d;\n  output q;\n" + body + std::format("  BUF_X1 o (.A(s{}_0), .Z(q));\nendmodule\n", stages);
    };
    const auto time = [](Latched &f, const std::string &what, double period)
    {
        f.sdc({std::format("create_clock -name clk -period {} [get_ports clk]", period).c_str(),
               std::format("set_input_delay {} -clock clk -clock_fall [get_ports d]", 0.6 * period).c_str()});
        const le::ext::ReadView view = f.session.read();
        ASSERT_TRUE(f.engine->delay_calc(view, f.scenario));
        ASSERT_TRUE(f.engine->clock_arrivals(view, f.scenario));
        const auto start = std::chrono::steady_clock::now();
        const auto data = f.engine->arrivals(view, f.scenario);
        const auto t0 = std::chrono::steady_clock::now();
        const auto slacks = f.engine->slacks(view, f.scenario);
        const auto t1 = std::chrono::steady_clock::now();
        const auto paths = find_paths(**slacks, {.hold = false, .max_paths = 2000});
        const auto t2 = std::chrono::steady_clock::now();
        std::size_t borrowing = 0;
        for (const EndpointSlack &e : (*slacks)->endpoints())
            (*slacks)->for_each_check(e.endpoint, [&](const Check &c) { borrowing += c.borrowed() > 0; });
        const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        std::cout << std::format("{:34} arrivals {:7.1f} ms  slack {:7.1f} ms  {} paths {:7.1f} ms  {} checks borrow, worst {:.1f} ps\n", what, ms(start, t0), ms(t0, t1),
                                 paths.size(), ms(t1, t2), borrowing, (*slacks)->summary(late).worst * 1e12);
    };
    for (int round = 0; round < 3; ++round)
    {
        Latched flops("bench_flops", design("bench_flops", "DFF_X1", false)), row("bench_row", design("bench_row", "LATCH_X1", false)),
            loop("bench_loop", design("bench_loop", "LATCH_X1", true));
        time(flops, "flops", 4);
        time(row, "latches, slow clock", 4);
        for (double period : {0.6, 0.5, 0.4, 0.3})
        {
            time(row, std::format("latches, period {}", period), period);
            time(loop, std::format("latches in a loop, period {}", period), period);
        }
    }
}
