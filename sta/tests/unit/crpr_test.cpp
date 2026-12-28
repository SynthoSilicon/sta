// Clock reconvergence pessimism removal (STA-066, plan §5.8.8): the credit by
// hand for each way two clock paths can share pins; which paths get none; exact
// slack and paths against a listing of every path, of random clock trees too;
// and everything kept results follow.

#include "moment_library.hpp"
#include "path_listing.hpp"

#include "model/analysis.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace sta::test;

    constexpr std::size_t every = 1000000;

    struct Crprs : Paths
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
        // The worst path to a pin; from a pin, when given.
        TimingPath worst(const char *to, int mm, const char *from = nullptr)
        {
            const Slacks &s = slacks();
            PathQuery q{.to = set({to}), .setup = mm == late, .hold = mm == early};
            if (from)
                q.from = set({from});
            const auto found = find_paths(s, q);
            EXPECT_EQ(found.size(), 1u) << to;
            return found.empty() ? TimingPath{} : found.front();
        }
        double credit(const char *to, int mm, const char *from = nullptr) { return worst(to, mm, from).check.credit; }
        // Late less early at a pin of a clock's network.
        double spread(const char *pin, const char *clock, int edge = rise, int rf = rise, bool driver = true)
        {
            const auto a = arrivals();
            const auto &n = a->network();
            const int c = n.clock(clock), p = n.point(c, n.graph().vertex(netlist->find_pin(pin), driver));
            EXPECT_GE(p, 0) << pin;
            return a->raw(c, p, late, edge, rf) - a->raw(c, p, early, edge, rf);
        }
        double endpoint(const char *pin, int mm)
        {
            const Slacks &s = slacks();
            const VertexId v = s.arrivals().graph().vertex(netlist->find_pin(pin), false);
            double out = std::numeric_limits<double>::infinity();
            for (const EndpointSlack &e : s.endpoints())
                if (e.endpoint == v && e.mm == mm)
                    out = std::min(out, e.slack);
            return out;
        }
        // RC on a net: without resistance, and with a coupling to nobody knows what.
        void couple(const char *net, double farads)
        {
            le::ext::WriteView view = session.write("extract");
            if (!view.root().get_rc_corner(corner))
                corner = *view.create_rc_corner({.name = "typ"});
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t node = rc.add_node();
            const sta::netlist::Index flat = netlist->find_net(net);
            for (const sta::netlist::Index pin : netlist->nets()[flat].pins)
                if (netlist->pins()[pin].is_port())
                    rc.add_port(node, le::OccurrenceOf<le::PortId>{netlist->pins()[pin].port, {}});
                else
                    rc.add_pin(node, netlist->pin_occurrence(pin));
            rc.add_capacitor(node, 0.001 * pf);
            rc.add_coupling(node, le::NetParasiticsId{}, 0, farads);
            ASSERT_TRUE(rc.create(view, corner, netlist->net_occurrence(flat), "mock"));
        }
        le::RcCornerId corner;
    };

    // Two flops with a clock buffer each, after one they share.
    const char *const tree = R"(
module tree (clk, d, q);
  input clk, d;
  output q;
  wire k, k1, k2, a, b;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(k1));
  CKBUF_X1 c2 (.A(k), .Z(k2));
  DFF_X1 r1 (.D(d), .CK(k1), .Q(a));
  INV_X1 u (.A(a), .Z(b));
  DFF_X1 r2 (.D(b), .CK(k2), .Q(q));
endmodule
)";
    // A register clock divided by two, and paths between the two clocks.
    const char *const divided = R"(
module divided (clk, d, q, p);
  input clk, d;
  output q, p;
  wire k, n, h, hb, a, b, c;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  DFF_X1 div (.D(n), .CK(k), .Q(h));
  INV_X1 i (.A(h), .Z(n));
  CKBUF_X1 c1 (.A(h), .Z(hb));
  DFF_X1 r1 (.D(d), .CK(k), .Q(a));
  DFF_X1 r2 (.D(a), .CK(hb), .Q(b));
  DFF_X1 r3 (.D(b), .CK(hb), .Q(c));
  DFF_X1 r4 (.D(c), .CK(k), .Q(q));
  BUF_X1 o (.A(b), .Z(p));
endmodule
)";
    const char *const clk2 = "create_clock -name clk -period 2 [get_ports clk]";
    const char *const propagated = "set_propagated_clock [all_clocks]";
    const char *const late_derate = "set_timing_derate -late 1.2";
    const char *const early_derate = "set_timing_derate -early 0.8";

    // Every endpoint's slack against the listing, and paths too.
    // (A statistical one's bound isn't the listing's to say.)
    void matches_listing(Crprs &f, const std::string &what, bool statistical = false)
    {
        SCOPED_TRACE(what);
        const Slacks &s = f.slacks();
        std::map<std::tuple<VertexId, int, int>, double> exact, plain;
        std::map<std::pair<int, int>, double> least;
        std::vector<Whole> all = f.all();
        for (const Whole &w : all)
        {
            const auto key = std::tuple(w.check.endpoint, w.check.mm, w.check.group);
            const double inf = std::numeric_limits<double>::infinity();
            double &x = exact.try_emplace(key, inf).first->second, &p = plain.try_emplace(key, inf).first->second,
                   &g = least.try_emplace({w.check.mm, w.check.group}, inf).first->second;
            x = std::min(x, w.slack());
            p = std::min(p, w.slack() - w.check.credit);
            g = std::min(g, w.slack());
        }
        ASSERT_EQ(s.endpoints().size(), exact.size());
        for (const EndpointSlack &e : s.endpoints())
        {
            const auto key = std::tuple(e.endpoint, e.mm, e.group);
            // Exact for violations and for the worst; never above it for others.
            if (statistical)
            {
                EXPECT_LE(e.slack, exact.at(key) + 1e-19) << f.name(e.endpoint);
                if (exact.at(key) < 0)
                    EXPECT_NEAR(e.slack, exact.at(key), 1e-19) << f.name(e.endpoint);
            }
            else if (plain.at(key) < 0 || plain.at(key) < least.at({e.mm, e.group}))
                EXPECT_NEAR(e.slack, exact.at(key), 1e-19) << f.name(e.endpoint);
            else
                EXPECT_NEAR(e.slack, plain.at(key), 1e-19) << f.name(e.endpoint);
        }
        for (const auto &[key, slack] : least)
            EXPECT_NEAR(s.summary(key.first, key.second).worst, slack, 1e-19);

        // The k worst of each endpoint, in order.
        for (const std::size_t nworst : {std::size_t{1}, std::size_t{4}, every})
        {
            std::map<std::tuple<VertexId, int, int>, std::vector<double>> found, expected;
            double last = 0;
            std::pair<int, int> group{-1, -1};
            for (const TimingPath &p : find_paths(s, {.max_paths = every, .nworst = nworst}))
            {
                const auto key = std::pair(p.check.mm, p.check.group);
                if (key == group)
                {
                    EXPECT_GE(p.slack(), last);
                }
                group = key;
                last = p.slack();
                found[{p.check.endpoint, p.check.mm, p.check.group}].push_back(p.slack());
            }
            for (const Whole &w : all)
                expected[{w.check.endpoint, w.check.mm, w.check.group}].push_back(w.slack());
            ASSERT_EQ(found.size(), expected.size());
            for (auto &[key, slacks] : expected)
            {
                std::ranges::sort(slacks);
                slacks.resize(std::min(slacks.size(), nworst));
                const std::vector<double> &here = found.at(key);
                ASSERT_EQ(here.size(), slacks.size());
                for (std::size_t i = 0; i < here.size(); ++i)
                    EXPECT_NEAR(here[i], slacks[i], 1e-19);
            }
        }
    }
}

// The shared buffer counted late and early, up to its output.
TEST(Crpr, ByHand)
{
    Crprs f("tree", tree);
    f.sdc({clk2, propagated, late_derate, early_derate});
    for (int mm : {early, late})
    {
        const TimingPath p = f.worst("r2/D", mm);
        const double shared = f.spread("c0/Z", "clk");
        EXPECT_GT(shared, 0.4 * 0.029 * ns);
        expect_near(p.check.credit, shared);
        EXPECT_EQ(p.check.same_edge, mm == early);
        expect_near(p.slack(), f.endpoint("r2/D", mm));
        const double with = p.slack();
        f.option("shared_clock_credit", "false");
        const TimingPath plain = f.worst("r2/D", mm);
        EXPECT_EQ(plain.check.credit, 0);
        expect_near(with, plain.slack() + shared);
        expect_near(plain.slack(), f.endpoint("r2/D", mm));
        f.undo();
    }
}

TEST(Crpr, SourceLatency)
{
    Crprs f("tree", tree);
    f.sdc({clk2, "set_clock_latency -source -early 0.1 clk", "set_clock_latency -source -late 0.4 clk"});
    // An ideal clock's too, whose network adds nothing.
    for (int mm : {early, late})
        expect_near(f.credit("r2/D", mm), 0.3 * ns);
    // What changes from cycle to cycle is only the same for one same edge.
    f.sdc({"set_clock_latency -source -early 0.1 -dynamic -0.02 clk", "set_clock_latency -source -late 0.4 -dynamic 0.05 clk"});
    expect_near(f.credit("r2/D", late), 0.23 * ns);
    expect_near(f.credit("r2/D", early), 0.3 * ns);
    // Not for hold a cycle later either.
    f.sdc({"set_multicycle_path -hold 1 -to [get_pins r2/D]"});
    expect_near(f.credit("r2/D", early), 0.23 * ns);
    f.undo();
    // More than there is to give back takes nothing.
    f.sdc({"set_clock_latency -source -late 0.4 -dynamic 0.9 clk"});
    EXPECT_EQ(f.credit("r2/D", late), 0);
    // -dynamic of the larger late value, and of the source's own.
    f.sdc({"set_clock_latency -source -late -min 0.6 -dynamic 0.1 clk"});
    expect_near(f.credit("r2/D", late), (0.5 - 0.12) * ns);
    f.sdc({"set_clock_latency -source -late 0.3 -dynamic 0.01 [get_ports clk]"});
    expect_near(f.credit("r2/D", late), (0.2 - 0.03) * ns);
}

// Edges at one time that come from two edges of the source: what changes from
// cycle to cycle isn't given back.
TEST(Crpr, SameTimeFromAnotherEdge)
{
    const char *const early_source = "set_clock_latency -source -early 0.1 -dynamic -0.02 clk", *const late_source = "set_clock_latency -source -late 0.4 -dynamic 0.05 clk";
    Crprs f("tree", tree);
    f.sdc({clk2, "create_generated_clock -name gen -source [get_ports clk] -edges {1 2 3} [get_pins c2/Z]", propagated, early_source, late_source});
    expect_near(f.credit("r2/D", early), 0.3 * ns);
    // Its edge at 2 is the source's at 0, a period late.
    f.sdc({"create_generated_clock -name gen -source [get_ports clk] -edges {1 2 3} -edge_shift {2 2 2} [get_pins c2/Z]", propagated});
    EXPECT_EQ(f.worst("r2/D", early).check.relation, 0);
    expect_near(f.credit("r2/D", early), 0.23 * ns);

    // Launched by the falling edge; the doubled clock's edges are all the source's rising one.
    std::string half = tree;
    half.replace(half.find("CKBUF_X1 c1"), 11, "INV_X1 c1");
    half.replace(half.find("module tree"), 11, "module half");
    Crprs g("half", half);
    g.sdc({clk2, "create_generated_clock -name gen -source [get_ports clk] -multiply_by 2 [get_pins c2/Z]", propagated, early_source, late_source});
    g.option("shared_clock_credit_edges", "either");
    EXPECT_EQ(g.worst("r2/D", early).check.relation, 0);
    expect_near(g.credit("r2/D", early), 0.23 * ns);
}

// A flop's path to itself shares its whole clock path, its own latency included.
TEST(Crpr, OneSamePin)
{
    Crprs f("self", R"(
module self (clk, q);
  input clk;
  output q;
  wire k, n;
  CKBUF_X1 c (.A(clk), .Z(k));
  DFF_X1 r (.D(n), .CK(k), .Q(q));
  INV_X1 u (.A(q), .Z(n));
endmodule
)");
    f.sdc({clk2, "set_clock_latency -min 0.1 clk", "set_clock_latency -max 0.25 clk"});
    for (int mm : {early, late})
        expect_near(f.credit("r/D", mm), 0.15 * ns);
    f.sdc({propagated, late_derate, early_derate});
    for (int mm : {early, late})
        expect_near(f.credit("r/D", mm), f.spread("r/CK", "clk"));
}

// An ideal clock's latency differs from pin to pin: only the source's is shared.
TEST(Crpr, IdealLatencyIsNotShared)
{
    Crprs f("tree", tree);
    f.sdc({clk2, "set_clock_latency -min 0.1 clk", "set_clock_latency -max 0.25 clk"});
    for (int mm : {early, late})
        EXPECT_EQ(f.credit("r2/D", mm), 0);
    // A clock gate's check is at its clock pin, which the launching clock goes on through.
    Crprs g("gate", R"(
module gate (clk, q);
  input clk;
  output q;
  wire gk, e;
  ICG_X1 cg (.CK(clk), .E(e), .GCK(gk));
  DFF_X1 r (.D(e), .CK(gk), .Q(q));
  INV_X1 u (.A(q), .Z(e));
endmodule
)");
    g.sdc({clk2, "set_clock_latency -min 0.1 clk", "set_clock_latency -max 0.25 clk"});
    for (int mm : {early, late})
        EXPECT_EQ(g.credit("cg/E", mm), 0);
}

// Launched by one transition of the shared buffer, caught by the other.
TEST(Crpr, OppositeTransitions)
{
    std::string half = tree;
    half.replace(half.find("CKBUF_X1 c2"), 11, "INV_X1 c2");
    half.replace(half.find("module tree"), 11, "module half");
    Crprs f("half", half);
    f.sdc({clk2, propagated, late_derate, early_derate, "set_timing_derate -late -rise 1.5 [get_cells c0]"});
    for (int mm : {early, late})
        EXPECT_EQ(f.credit("r2/D", mm), 0);
    matches_listing(f, "same");
    f.option("shared_clock_credit_edges", "either");
    const double up = f.spread("c0/Z", "clk", rise, rise), down = f.spread("c0/Z", "clk", fall, fall);
    EXPECT_LT(down, up);
    for (int mm : {early, late})
        expect_near(f.credit("r2/D", mm), down);
    f.any_transition = true;
    matches_listing(f, "either");
}

// Between a clock and one divided from it, up to where the divider's clock
// branches off; and between two divided ones.
TEST(Crpr, GeneratedClocks)
{
    Crprs f("divided", divided);
    f.sdc({clk2, "create_generated_clock -name half -source [get_ports clk] -divide_by 2 [get_pins div/Q]", propagated, late_derate, early_derate,
           "set_clock_latency -source -early 0.1 clk", "set_clock_latency -source -late 0.2 clk"});
    const double shared = f.spread("c0/Z", "clk");
    EXPECT_GT(shared, 0.1 * ns);
    for (int mm : {early, late})
    {
        expect_near(f.credit("r2/D", mm), shared);
        expect_near(f.credit("r4/D", mm), shared);
        // The divider's own delay is shared too.
        const double both = f.spread("c1/Z", "half");
        EXPECT_GT(both, shared);
        expect_near(f.credit("r3/D", mm), both);
    }
    matches_listing(f, "divided");
    // A latency of its own cuts the divided clock off from its master.
    f.sdc({"set_clock_latency -source 0.3 half"});
    for (int mm : {early, late})
    {
        EXPECT_EQ(f.credit("r2/D", mm), 0);
        expect_near(f.credit("r3/D", mm), f.spread("c1/Z", "half"));
    }
}

// Neighbours of the shared part may do something else in the next cycle: their part of
// the difference is given back only to a check between one and the same edge.
TEST(Crpr, Crosstalk)
{
    std::string deep = tree;
    deep.replace(deep.find("  CKBUF_X1 c0 (.A(clk), .Z(k));"), 31, "  wire k0;\n  CKBUF_X1 c (.A(clk), .Z(k0));\n  CKBUF_X1 c0 (.A(k0), .Z(k));");
    deep.replace(deep.find("module tree"), 11, "module deep");
    Crprs f("deep", deep);
    f.sdc({clk2, propagated, "set_input_transition 0.05 [get_ports clk]"});
    f.couple("k0", 0.01 * pf);
    for (int mm : {early, late})
        EXPECT_EQ(f.credit("r2/D", mm), 0);
    f.option("crosstalk", "true");
    const double shared = f.spread("c0/Z", "clk");
    EXPECT_GT(shared, 1e-12);
    EXPECT_NEAR(f.credit("r2/D", early), shared, 1e-18);
    // The slew the noise makes is in the cell's delay behind it, which is given back.
    const double noise = [&]
    {
        const auto a = f.arrivals();
        const auto &d = *a->delays_ptr();
        const auto &graph = d.graph();
        const auto *delta = d.crosstalk(graph.in_edges(graph.vertex(f.netlist->find_pin("c0/A"), false)).front());
        EXPECT_TRUE(delta);
        return delta ? delta->delay[late][rise] - delta->delay[early][rise] : 0.0;
    }();
    EXPECT_GT(noise, 1e-12);
    EXPECT_NEAR(f.credit("r2/D", late), std::max(0.0, shared - noise), 1e-18);
    matches_listing(f, "crosstalk");
    f.sdc({"set_multicycle_path -hold 1 -to [get_pins r2/D]"});
    EXPECT_NEAR(f.credit("r2/D", early), std::max(0.0, shared - noise), 1e-18);
    f.undo();
    // With its own derate, and beside others.
    f.sdc({"set_timing_derate -late -dynamic 2", "set_timing_derate -early -static 0.8"});
    matches_listing(f, "derated crosstalk");
    f.option("shared_clock_credit_edges", "either");
    f.any_transition = true;
    matches_listing(f, "any transition");
}

// Through a master's way to its divided clock too.
TEST(Crpr, CrosstalkThroughADivider)
{
    Crprs f("divided", divided);
    f.sdc({clk2, "create_generated_clock -name half -source [get_ports clk] -divide_by 2 [get_pins div/Q]", propagated, late_derate, early_derate,
           "set_input_transition 0.05 [get_ports clk]"});
    f.couple("k", 0.01 * pf);
    f.couple("h", 0.01 * pf);
    const double quiet = f.credit("r3/D", late);
    f.option("crosstalk", "true");
    const double both = f.spread("c1/Z", "half");
    EXPECT_NEAR(f.credit("r3/D", early), both, 1e-18);
    EXPECT_LT(f.credit("r3/D", late), both - 1e-12);
    EXPECT_GE(f.credit("r3/D", late), quiet);
    matches_listing(f, "divided");
}

// Two clocks divided from one, which part after the divider.
TEST(Crpr, SharedPastADivider)
{
    Crprs f("ripple", R"(
module ripple (clk, d, q);
  input clk, d;
  output q;
  wire n, h, x, y, a;
  DFF_X1 div (.D(n), .CK(clk), .Q(h));
  INV_X1 i (.A(h), .Z(n));
  CKBUF_X1 c1 (.A(h), .Z(x));
  CKBUF_X1 c2 (.A(h), .Z(y));
  DFF_X1 r1 (.D(d), .CK(x), .Q(a));
  DFF_X1 r2 (.D(a), .CK(y), .Q(q));
endmodule
)");
    f.sdc({clk2, "create_generated_clock -name one -source [get_ports clk] -divide_by 2 [get_pins c1/Z]",
           "create_generated_clock -name two -source [get_ports clk] -divide_by 2 [get_pins c2/Z]", propagated, late_derate, early_derate});
    // The late and the early arrival at the divider's output.
    const auto a = f.arrivals();
    double at[2] = {};
    for (int mm : {early, late})
        for (const auto &s : a->source_way(a->network().clock("one"), 0, mm, rise).steps)
            if (s.vertex == vertex(a->network(), "div/Q"))
                at[mm] = s.arrival;
    EXPECT_GT(at[late], at[early]);
    for (int mm : {early, late})
        expect_near(f.credit("r2/D", mm), at[late] - at[early]);
    f.any_transition = true;
    f.option("shared_clock_credit_edges", "either");
    matches_listing(f, "either");
}

// The late way goes through one of a mux's inputs and the early one through the
// other: what is after the mux is shared all the same.
TEST(Crpr, WaysThatMeetAgain)
{
    Crprs f("meet", R"(
module meet (clk, s, d, q);
  input clk, s, d;
  output q;
  wire x, y, z, m, k1, k2, a;
  CKBUF_X1 b1 (.A(clk), .Z(x));
  CKBUF_X1 b2 (.A(x), .Z(y));
  MUX2_X1 mx (.I0(clk), .I1(y), .S(s), .Z(m));
  CKBUF_X1 c1 (.A(m), .Z(k1));
  CKBUF_X1 c2 (.A(m), .Z(k2));
  DFF_X1 r1 (.D(d), .CK(k1), .Q(a));
  DFF_X1 r2 (.D(a), .CK(k2), .Q(q));
endmodule
)");
    f.sdc({clk2, propagated});
    const double shared = f.spread("mx/Z", "clk");
    EXPECT_GT(shared, 0.05 * ns);
    for (int mm : {early, late})
        expect_near(f.credit("r2/D", mm), shared);
    matches_listing(f, "meet");
}

// Only what launches at one clock pin and is caught at another gets a credit.
TEST(Crpr, PathsWithoutCredit)
{
    Crprs f("web", web);
    constrain(f);
    f.sdc({propagated, late_derate, early_derate, "create_clock -name alone -period 0.75 -add [get_ports cb]"});
    std::size_t with = 0;
    for (const TimingPath &p : (f.slacks(), find_paths(*f.timed, {.max_paths = every, .nworst = every})))
    {
        const Tag tag = Arrivals::tag(p.check.launch);
        if (p.start != Fanin::Kind::launch || p.check.kind == CheckKind::output || tag.clock != p.check.clock)
        {
            EXPECT_EQ(p.check.credit, 0);
        }
        with += p.check.credit > 0;
    }
    EXPECT_GT(with, 0u);

    Crprs g("tree", tree);
    g.sdc({clk2, propagated, late_derate, early_derate, "set_max_delay 1 -to [get_pins r2/D]"});
    // Latency counts with a maximum delay, and is still shared.
    expect_near(g.credit("r2/D", late), g.spread("c0/Z", "clk"));
    g.undo();
    g.sdc({"set_max_delay 1 -ignore_clock_latency -to [get_pins r2/D]"});
    EXPECT_EQ(g.credit("r2/D", late), 0);
}

// The worst path is another once each has its credit.
TEST(Crpr, AnotherPathIsWorst)
{
    Crprs f("two", R"(
module two (clk, d, q);
  input clk, d;
  output q;
  wire k, near, far, a, b, a1, n;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(near));
  CKBUF_X1 c2 (.A(clk), .Z(far));
  DFF_X1 r1 (.D(d), .CK(near), .Q(a));
  DFF_X1 r2 (.D(d), .CK(far), .Q(b));
  BUF_X1 u (.A(b), .Z(a1));
  NAND2_X1 g (.A(a), .B(a1), .Z(n));
  DFF_X1 r3 (.D(n), .CK(near), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", propagated, "set_timing_derate -late -clock 1.5", "set_timing_derate -early -clock 0.5"});
    f.option("shared_clock_credit", "false");
    EXPECT_EQ(f.name(f.worst("r3/D", late).points.front().vertex), "r1/CK");
    f.undo();
    const TimingPath p = f.worst("r3/D", late);
    EXPECT_EQ(f.name(p.points.front().vertex), "r2/CK");
    EXPECT_LT(p.slack(), 0);
    expect_near(f.endpoint("r3/D", late), p.slack());
    EXPECT_LT(p.slack(), f.worst("r3/D", late, "r1/CK").slack());
    matches_listing(f, "two");
}

// Endpoints above the threshold keep a slack that is no better than the real one,
// but for the worst of each group.
TEST(Crpr, Threshold)
{
    Crprs f("chain3", R"(
module chain3 (clk, d, q);
  input clk, d;
  output q;
  wire k, a, b, c, n, m;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  DFF_X1 r1 (.D(d), .CK(k), .Q(a));
  INV_X1 u1 (.A(a), .Z(n));
  INV_X1 u2 (.A(n), .Z(m));
  DFF_X1 r2 (.D(m), .CK(k), .Q(b));
  DFF_X1 r3 (.D(b), .CK(k), .Q(q));
endmodule
)");
    f.sdc({clk2, propagated, late_derate, early_derate, "set_clock_latency -source -late 0.01 clk"});
    const double credit = f.credit("r3/D", late);
    EXPECT_GT(credit, 0);
    expect_near(f.endpoint("r2/D", late), f.worst("r2/D", late).slack());
    EXPECT_LT(f.slacks().summary(late).worst, f.worst("r3/D", late).slack() - credit); // so r3's isn't looked at
    expect_near(f.endpoint("r3/D", late), f.worst("r3/D", late).slack() - credit);
    f.option("shared_clock_credit_below", "5");
    expect_near(f.endpoint("r3/D", late), f.worst("r3/D", late).slack());
}

// A cell checked at two clock pins: a path meets the tighter once each has its credit.
TEST(Crpr, TwoClockPins)
{
    const char *const library = R"(library (pair) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (TWO_X1) { ff (IQ, IQN) { clocked_on : "CA"; next_state : "D"; }
    pin (CA) { direction : input; clock : true; capacitance : 0.0018; }
    pin (CB) { direction : input; clock : true; capacitance : 0.0018; }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CA"; timing_type : rising_edge; timing_sense : non_unate; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.1"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } }
    pin (D) { direction : input; capacitance : 0.0015;
      timing () { related_pin : "CA"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.05"); } fall_constraint (scalar) { values ("0.05"); } }
      timing () { related_pin : "CB"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.04"); } fall_constraint (scalar) { values ("0.04"); } } } }
}
)";
    Crprs f("pair", R"(
module TWO_X1 (CA, CB, D, Q);
  input CA, CB, D;
  output Q;
endmodule
module pair (clk, d, q);
  input clk, d;
  output q;
  wire k, k1, m, m1, k2, a;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(k1));
  CKBUF_X1 c2 (.A(clk), .Z(m));
  CKBUF_X1 c3 (.A(m), .Z(m1));
  CKBUF_X1 c4 (.A(m1), .Z(k2));
  DFF_X1 r1 (.D(d), .CK(k1), .Q(a));
  TWO_X1 r2 (.CA(k1), .CB(k2), .D(a), .Q(q));
endmodule
)",
            {library});
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", propagated, "set_timing_derate -late -clock 2", "set_timing_derate -early -clock 0.4"});
    double least = std::numeric_limits<double>::infinity();
    std::vector<double> plain, credited;
    f.slacks();
    for (const Whole &w : f.all())
        if (f.name(w.check.endpoint) == "r2/D")
        {
            least = std::min(least, w.slack());
            (f.name(w.check.clock_vertex) == "r2/CA" ? plain : credited).push_back(w.slack());
        }
    ASSERT_FALSE(plain.empty());
    ASSERT_FALSE(credited.empty());
    const TimingPath p = f.worst("r2/D", late);
    expect_near(p.slack(), least);
    EXPECT_EQ(f.name(p.check.clock_vertex), "r2/CB");
    EXPECT_EQ(f.name(p.capture_clock.back().vertex), "r2/CB");
    expect_near(f.endpoint("r2/D", late), least);
    // Without credit the other pin's check is the tighter.
    f.option("shared_clock_credit", "false");
    EXPECT_EQ(f.name(f.worst("r2/D", late).check.clock_vertex), "r2/CA");
}

// Random trees with buffers, inverters, XORs and muxes, and random logic.
TEST(Crpr, RandomDesigns)
{
    std::size_t credited = 0, violated = 0, filtered = 0, shared = 0;
    for (unsigned seed = 1; seed <= 120; ++seed)
    {
        SCOPED_TRACE(seed);
        std::mt19937 random(seed);
        auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        std::string body, wires;
        std::vector<std::string> ck{"clk"};
        for (int i = 0; i < 9; ++i)
        {
            // Mostly on the last ones, for depth.
            auto net = [&] { return ck[ck.size() - 1 - pick(std::min<std::size_t>(ck.size(), 4))]; };
            wires += std::format("  wire k{};\n", i);
            const std::size_t kind = pick(8);
            if (kind == 0)
                body += std::format("  MUX2_X1 c{0} (.I0({1}), .I1({2}), .S(s), .Z(k{0}));\n", i, net(), net());
            else if (kind == 1)
                body += std::format("  XOR2_X1 c{0} (.A({1}), .B(s), .Z(k{0}));\n", i, net());
            else
                body += std::format("  {3} c{0} (.A({1}), .Z(k{0}));{2}\n", i, net(), "", kind < 4 ? "INV_X1" : "CKBUF_X1");
            ck.push_back(std::format("k{}", i));
        }
        std::vector<std::string> nets{"d"};
        for (int i = 0; i < 5; ++i)
            nets.push_back(std::format("q{}", i));
        for (int i = 0; i < 9; ++i)
        {
            auto net = [&] { return nets[pick(nets.size())]; };
            wires += std::format("  wire n{};\n", i);
            if (pick(3))
                body += std::format("  NAND2_X1 g{0} (.A({1}), .B({2}), .Z(n{0}));\n", i, net(), net());
            else
                body += std::format("  XOR2_X1 g{0} (.A({1}), .B({2}), .Z(n{0}));\n", i, net(), net());
            nets.push_back(std::format("n{}", i));
        }
        for (int i = 0; i < 5; ++i)
        {
            wires += std::format("  wire q{};\n", i);
            body += std::format("  DFF_X1 r{0} (.D(n{1}), .CK({2}), .Q(q{0}));\n", i, 8 - i, ck[1 + pick(ck.size() - 1)]);
        }
        const std::string name = std::format("crpr{}", seed);
        const bool statistical = seed > 40, moments = seed > 80;
        Crprs f(name, "module " + name + " (clk, s, d, y);\n  input clk, s, d;\n  output y;\n" + wires + body + "  BUF_X1 o (.A(n7), .Z(y));\nendmodule\n",
                moments ? std::vector{with_moments(standard_library(), 0.15)} : std::vector<std::string>{});
        const std::string late_cell = std::format("set_timing_derate -late 1.6 [get_cells c{}]", pick(9)),
                          early_cell = std::format("set_timing_derate -early 0.4 [get_cells c{}]", pick(9));
        f.sdc({"create_clock -name clk -period 0.3 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_output_delay 0.1 -clock clk [get_ports y]",
               propagated, late_derate, early_derate, late_cell.c_str(), early_cell.c_str(), "set_clock_latency -source -late 0.02 clk"});
        if (seed % 2)
            f.sdc({"create_generated_clock -name gen -source [get_ports clk] -divide_by 1 [get_pins c3/Z]", propagated});
        f.any_transition = seed % 3 == 0;
        if (f.any_transition)
            f.option("shared_clock_credit_edges", "either");
        if (statistical)
            f.vary_all();
        matches_listing(f, "all", statistical);
        const auto all = f.all();
        for (const Whole &w : all)
        {
            credited += w.check.credit > 0;
            shared += w.check.shared_spread.variance > 0;
            violated += w.slack() < 0;
        }
        for (int i = 0; i < 4; ++i)
        {
            const std::string from = std::format("r{}/CK", pick(5)), gate = std::format("g{}/Z", pick(9));
            PathQuery q{.max_paths = 1 + pick(30), .nworst = 1 + pick(5)};
            if (i % 2)
                q.from = f.set({from.c_str()});
            if (i > 0)
                q.through = {f.set({gate.c_str()})};
            if (i == 3)
                q.slack_lesser_than = 0.0;
            // By group: the worst that match, at most nworst of an endpoint.
            std::map<std::pair<int, int>, std::vector<const Whole *>> groups;
            for (const Whole &w : all)
                if (matches(w, q))
                    groups[{w.check.mm == late ? 0 : 1, w.check.group}].push_back(&w);
            std::vector<double> expected;
            for (auto &[key, list] : groups)
            {
                std::ranges::stable_sort(list, {}, &Whole::slack);
                std::map<VertexId, std::size_t> per;
                std::size_t n = 0;
                for (const Whole *w : list)
                    if (n < q.max_paths && per[w->check.endpoint] < q.nworst)
                    {
                        ++n;
                        ++per[w->check.endpoint];
                        expected.push_back(w->slack());
                    }
            }
            const auto found = find_paths(*f.timed, q);
            ASSERT_EQ(found.size(), expected.size());
            for (std::size_t k = 0; k < found.size(); ++k)
                EXPECT_NEAR(found[k].slack(), expected[k], 1e-19);
            filtered += found.size();
        }
    }
    EXPECT_GT(credited, 1000u);
    EXPECT_GT(shared, 1000u);
    EXPECT_GT(violated, 1000u);
    EXPECT_GT(filtered, 500u);
}

TEST(Crpr, SameForAnyThreadCount)
{
    std::string outs, body;
    for (int i = 0; i < 200; ++i)
        body += std::format("  wire q{0}, n{0}, k{0};\n  CKBUF_X1 c{0} (.A({2}), .Z(k{0}));\n  DFF_X1 r{0} (.D(n{0}), .CK(k{0}), .Q(q{0}));\n"
                            "  NAND2_X1 g{0} (.A(q{0}), .B({1}), .Z(n{0}));\n",
                            i, i ? std::format("n{}", i / 2) : "d", i ? std::format("k{}", (i - 1) / 2) : "clk");
    Crprs f("bushy", "module bushy (clk, d);\n  input clk, d;\n" + body + "endmodule\n");
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", propagated, late_derate, early_derate});
    const auto kept = (f.slacks(), f.timed);
    EXPECT_GT(kept->summary(late).violations, 100u);
    for (int threads : {1, 8})
    {
        sta::util::Executor executor(threads);
        le::ext::ReadView view = f.session.read();
        const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
        const auto again = Slacks::run(view.root(),
                                       {.arrivals = kept->arrivals_ptr(),
                                        .binding = {*f.engine->corner_binding(view, corner, false), *f.engine->corner_binding(view, corner, true)},
                                        .libraries = f.engine->libraries(view.root()),
                                        .crpr = true},
                                       &executor, nullptr);
        ASSERT_TRUE(again);
        ASSERT_EQ((*again)->endpoints().size(), kept->endpoints().size());
        for (std::size_t i = 0; i < kept->endpoints().size(); ++i)
            EXPECT_EQ((*again)->endpoints()[i].slack, kept->endpoints()[i].slack);
    }
}

// Several endpoints' credit is worked out at once, as many as there are paths to find.
TEST(Crpr, SamePathsForAnyThreadCount)
{
    std::string body;
    for (int i = 0; i < 200; ++i)
        body += std::format("  wire q{0}, n{0}, k{0};\n  CKBUF_X1 c{0} (.A({2}), .Z(k{0}));\n  DFF_X1 r{0} (.D(n{0}), .CK(k{0}), .Q(q{0}));\n"
                            "  NAND2_X1 g{0} (.A(q{0}), .B({1}), .Z(n{0}));\n",
                            i, i ? std::format("n{}", i / 2) : "d", i ? std::format("k{}", (i - 1) / 2) : "clk");
    for (const bool statistical : {false, true})
    {
        SCOPED_TRACE(statistical);
        Crprs f(statistical ? "bushy_varied" : "bushy_plain", std::format("module {} (clk, d);\n  input clk, d;\n", statistical ? "bushy_varied" : "bushy_plain") + body + "endmodule\n");
        f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", propagated, late_derate, early_derate});
        if (statistical)
            f.vary_all();
        const Slacks &s = f.slacks();
        const auto list = [&](const PathQuery &q, sta::util::Executor *executor)
        {
            std::vector<std::vector<std::tuple<double, double, VertexId, int, EdgeId>>> out;
            for (const TimingPath &p : find_paths(s, q, executor))
            {
                auto &points = out.emplace_back();
                for (const auto &x : p.points)
                    points.emplace_back(p.slack(), p.check.credit, x.vertex, x.rf, x.edge);
            }
            return out;
        };
        const PathQuery all{.hold = false, .max_paths = every, .nworst = 3};
        const auto first = list(all, nullptr);
        ASSERT_GT(first.size(), 400u);
        for (const int threads : {1, 3, 8})
        {
            sta::util::Executor executor(threads);
            EXPECT_EQ(list(all, &executor), first);
            // Fewer paths are the first of them, however many endpoints are looked at together.
            for (const std::size_t n : {1, 2, 5, 31, 32, 33, 100})
            {
                PathQuery q = all;
                q.max_paths = n;
                EXPECT_EQ(list(q, &executor), std::vector(first.begin(), first.begin() + static_cast<std::ptrdiff_t>(n))) << n;
            }
            PathQuery q = all;
            q.slack_lesser_than = std::get<0>(first[50].front());
            const auto below = list(q, &executor);
            ASSERT_LE(below.size(), 50u);
            EXPECT_EQ(below, std::vector(first.begin(), first.begin() + static_cast<std::ptrdiff_t>(below.size())));
        }
    }
}

// Read, change one thing the kept slack's credit depends on, read again; then
// undo it, redo it and undo it.
TEST(Crpr, FollowsEachDependency)
{
    Crprs f("follow", R"(
module follow (clk, s, d, q);
  input clk, s, d;
  output q;
  wire m, k, k1, k2, a, b;
  MUX2_X1 mx (.I0(clk), .I1(clk), .S(s), .Z(m));
  CKBUF_X1 c0 (.A(m), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(k1));
  INV_X1 c2 (.A(k), .Z(k2));
  DFF_X1 r1 (.D(d), .CK(k1), .Q(a));
  DFF_X1 r2 (.D(a), .CK(k1), .Q(b));
  DFF_X1 r3 (.D(b), .CK(k2), .Q(q));
endmodule
)");
    f.sdc({clk2, propagated, late_derate, early_derate, "set_clock_latency -source -early 0.1 -dynamic -0.01 clk", "set_clock_latency -source -late 0.2 -dynamic 0.02 clk"});
    f.couple("k", 0.01 * pf);
    // The credit of each path and the endpoints' slack.
    const auto see = [&]
    {
        std::vector<double> out;
        for (const TimingPath &p : (f.slacks(), find_paths(*f.timed, {.max_paths = every, .nworst = every})))
            out.push_back(p.check.credit);
        for (const EndpointSlack &e : f.timed->endpoints())
            out.push_back(e.slack);
        return out;
    };
    const std::vector<double> base = see();
    EXPECT_GT(*std::ranges::max_element(base), 0);
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = see();
        EXPECT_FALSE(changed == base);
        f.undo();
        EXPECT_TRUE(see() == base);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_TRUE(see() == changed);
        f.undo();
        EXPECT_TRUE(see() == base);
    };
    const auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    follows("shared_clock_credit", [&] { f.option("shared_clock_credit", "false"); });
    follows("shared_clock_credit_edges", [&] { f.option("shared_clock_credit_edges", "either"); });
    follows("shared_clock_credit_below", [&] { f.option("shared_clock_credit_below", "9"); });
    follows("the clock's delays", sdc("set_timing_derate -late 1.4 [get_cells c0]"));
    follows("a source latency", sdc("set_clock_latency -source -late 0.3 -dynamic 0.02 clk"));
    follows("its dynamic part", sdc("set_clock_latency -source -late 0.2 -dynamic 0.05 clk"));
    follows("an ideal network", sdc("set_clock_latency 0.1 clk"));
    follows("a multicycle", sdc("set_multicycle_path -hold 1 -to [get_pins r2/D]"));
    follows("a delay without latency", sdc("set_max_delay 1 -ignore_clock_latency -to [get_pins r2/D]"));
    follows("the clock's way", sdc("set_clock_sense -stop_propagation [get_pins c1/Z]"));
    follows("a generated clock", sdc("create_generated_clock -name gen -source [get_ports clk] -divide_by 1 [get_pins c1/Z]"));
    follows("crosstalk", [&] { f.option("crosstalk", "true"); });
    f.option("crosstalk", "true");
    const std::vector<double> noisy = see();
    f.sdc({"set_timing_derate -late -dynamic 2 [get_nets k]"});
    EXPECT_FALSE(see() == noisy);
    f.undo();
    EXPECT_TRUE(see() == noisy);
    f.undo();
    follows("the netlist",
            [&]
            {
                le::ext::WriteView view = f.session.write("cut");
                ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "r1")));
            });
}
