// The timing graph (STA-021, plan §5.3): vertices and edges counted by hand
// per fixture, check arcs apart, latch D->Q flags, bidirectional pins, CSR
// with overflow and tombstones, and per-corner arc binding.

#include "design_fixture.hpp"
#include "engine/engine.hpp"
#include "graph/timing_graph.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <format>
#include <set>
#include <tuple>

namespace
{
    using sta::graph::EdgeId;
    using sta::graph::EdgeKind;
    using sta::graph::TimingGraph;
    using sta::graph::VertexId;
    using sta::test::DesignFixture;

    std::shared_ptr<TimingGraph> build(DesignFixture &f)
    {
        auto linked = f.link();
        EXPECT_TRUE(linked) << (linked ? "" : linked.error().text);
        return linked ? TimingGraph::build(*linked) : nullptr;
    }

    // "from -> to" of every live edge, by pin name, sorted.
    std::multiset<std::string> edge_names(const TimingGraph &g, EdgeKind kind)
    {
        std::multiset<std::string> out;
        for (const auto &edge : g.edges())
            if (!edge.removed && edge.kind == kind)
                out.insert(g.netlist().pin_name(g.vertices()[edge.from].pin) + " -> " + g.netlist().pin_name(g.vertices()[edge.to].pin));
        return out;
    }

    // A library with a bidirectional pad cell and a pulse-width check.
    const std::string bidi_library = R"(library (bidi) {
  time_unit : "1ns";
  capacitive_load_unit (1, pf);
  lu_table_template (t) { variable_1 : input_net_transition; index_1 ("0.1, 0.2"); }
  cell (PAD_X1) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (EN) { direction : input; capacitance : 0.001;
      timing () { timing_type : min_pulse_width; rise_constraint (t) { values ("0.1, 0.1"); } }
    }
    pin (PAD) { direction : inout; capacitance : 0.002; three_state : "!EN";
      timing () { related_pin : "A"; cell_rise (t) { values ("0.1, 0.2"); } }
      timing () { related_pin : "EN"; timing_type : three_state_enable; cell_rise (t) { values ("0.1, 0.2"); } }
    }
    pin (Y) { direction : output;
      timing () { related_pin : "PAD"; cell_rise (t) { values ("0.1, 0.2"); } }
    }
  }
})";
}

// chain: 4 cell edges, 5 net edges, no checks.
TEST(Graph, Chain)
{
    DesignFixture f("chain");
    auto g = build(f);
    ASSERT_TRUE(g);
    const auto stats = g->stats();
    EXPECT_EQ(stats.vertices, 10u);  // 8 pins and 2 ports
    EXPECT_EQ(stats.cell_edges, 4u);
    EXPECT_EQ(stats.net_edges, 5u);
    EXPECT_EQ(stats.checks, 0u);
    EXPECT_EQ(edge_names(*g, EdgeKind::net),
              (std::multiset<std::string>{"in -> u1/A", "u1/Z -> u2/A", "u2/Z -> u3/A", "u3/Z -> u4/A", "u4/Z -> out"}));
    // The input port is a startpoint, the output port an endpoint.
    const VertexId in = g->vertex(f.link().value()->find_port("in"));
    EXPECT_TRUE(g->vertices()[in].drives);
    EXPECT_TRUE(g->in_edges(in).empty());
    EXPECT_EQ(g->out_edges(in).size(), 1u);
}

// reg2reg: flops' clock-to-output and clear arcs are edges; setup, hold,
// recovery and removal are checks on the constrained pin.
TEST(Graph, Reg2Reg)
{
    DesignFixture f("reg2reg");
    auto g = build(f);
    ASSERT_TRUE(g);
    const auto stats = g->stats();
    // ckb 1, tie 0, r1 2 (CK->Q, RN->Q), r2 1, g1 2, g2 3, r3 2.
    EXPECT_EQ(stats.cell_edges, 11u);
    // clk 1, ck1 3, rst_n 2, a 1, b 1, q1 2, q2 1, n1 1, tie1 1, n2 1, out 1.
    EXPECT_EQ(stats.net_edges, 15u);
    // r1 and r3: setup, hold, recovery, removal; r2: setup, hold.
    EXPECT_EQ(stats.checks, 10u);
    const auto &n = g->netlist();
    const VertexId d = g->vertex(n.find_pin("r2/D")), ck = g->vertex(n.find_pin("r2/CK"));
    ASSERT_EQ(g->checks_at(d).size(), 2u);
    for (std::uint32_t c : g->checks_at(d))
        EXPECT_EQ(g->checks()[c].related, ck);
    EXPECT_EQ(g->checks_at(g->vertex(n.find_pin("r1/RN"))).size(), 2u);
    // No edge into D from the clock.
    for (EdgeId e : g->in_edges(d))
        EXPECT_EQ(g->edges()[e].kind, EdgeKind::net);
}

// tristate: both enable arcs are edges; both drivers feed the buffer.
TEST(Graph, Tristate)
{
    DesignFixture f("tristate");
    auto g = build(f);
    ASSERT_TRUE(g);
    EXPECT_EQ(g->stats().cell_edges, 7u);  // ta 3, tb 3, ob 1
    EXPECT_EQ(g->stats().net_edges, 7u);   // 4 inputs, 2 onto the bus, ob -> out
    EXPECT_EQ(g->in_edges(g->vertex(g->netlist().find_pin("ob/A"))).size(), 2u);
}

// hier: the graph of the flat netlist, across both occurrences of mid.
TEST(Graph, Hier)
{
    DesignFixture f("hier");
    auto g = build(f);
    ASSERT_TRUE(g);
    EXPECT_EQ(g->stats().cell_edges, 7u);
    EXPECT_EQ(g->stats().net_edges, 11u);
    EXPECT_EQ(g->stats().checks, 4u);
    const auto nets = edge_names(*g, EdgeKind::net);
    EXPECT_EQ(nets.count("u_mid1/u_buf/Z -> u_mid2/u_leaf/u_inv/A"), 1u);
    EXPECT_EQ(nets.count("u_mid1/u_buf/Z -> u_out/A"), 1u);
}

// latchy: the latches' D->Q arcs are flagged.
TEST(Graph, LatchEdgesAreFlagged)
{
    DesignFixture f("latchy");
    auto g = build(f);
    ASSERT_TRUE(g);
    EXPECT_EQ(g->stats().latch_edges, 2u);
    for (const auto &edge : g->edges())
        if (edge.latch_d_q)
            EXPECT_EQ(g->netlist().pins()[g->vertices()[edge.from].pin].name, "D");
}

// A bidirectional pin has a load vertex and a driver vertex; a pulse-width
// check with no related pin is a check with no related vertex.
// An integrated clock-gating cell holds a latch, but its clock-to-gated-clock
// arc is an ordinary delay edge.
TEST(Graph, ClockGatesAreNotLatches)
{
    DesignFixture f("gated");
    auto g = build(f);
    ASSERT_TRUE(g);
    EXPECT_EQ(g->stats().latch_edges, 0u);
    const auto &n = g->netlist();
    g->levelize();
    EXPECT_GT(g->level(g->vertex(n.find_pin("icg/GCK"), true)), g->level(g->vertex(n.find_pin("icg/CK"), false)));
}

TEST(Graph, BidirectionalPinsGetTwoVertices)
{
    DesignFixture f("pad", R"(module PAD_X1 (A, EN, PAD, Y);
  input A, EN;
  inout PAD;
  output Y;
endmodule
module pad (a, en, io, y);
  input a, en;
  inout io;
  output y;
  PAD_X1 u_pad (.A(a), .EN(en), .PAD(io), .Y(y));
endmodule
)",
                    {bidi_library});
    auto g = build(f);
    ASSERT_TRUE(g);
    const auto &n = g->netlist();
    const auto pad = n.find_pin("u_pad/PAD");
    ASSERT_NE(pad, sta::netlist::none);
    const VertexId load = g->vertex(pad, false), driver = g->vertex(pad, true);
    EXPECT_NE(load, driver);
    EXPECT_TRUE(g->vertices()[load].loads);
    EXPECT_TRUE(g->vertices()[driver].drives);
    // A->PAD and EN->PAD enter the driver side; PAD->Y leaves the load side.
    EXPECT_EQ(g->in_edges(driver).size(), 2u);
    ASSERT_EQ(g->out_edges(load).size(), 1u);
    EXPECT_EQ(g->vertices()[g->edges()[g->out_edges(load)[0]].to].pin, n.find_pin("u_pad/Y"));
    // The inout port io: its driver side feeds PAD's load side, PAD's driver side feeds io's load side.
    const auto io = n.find_port("io");
    EXPECT_EQ(g->out_edges(g->vertex(io, true)).size(), 1u);
    EXPECT_EQ(g->in_edges(g->vertex(io, false)).size(), 1u);
    EXPECT_EQ(g->stats().vertices, n.pins().size() + 2);  // PAD and io have two each
    ASSERT_EQ(g->stats().checks, 1u);
    EXPECT_EQ(g->checks()[0].related, sta::graph::none);
    EXPECT_EQ(g->checks()[0].constrained, g->vertex(n.find_pin("u_pad/EN")));
}

// Insertions go to the overflow lists and deletions are tombstones until
// compaction, which happens past 5 % of the edges.
TEST(Graph, OverflowAndTombstones)
{
    DesignFixture f("reg2reg");
    auto g = build(f);
    ASSERT_TRUE(g);
    const auto &n = g->netlist();
    const VertexId z = g->vertex(n.find_pin("g1/Z")), b = g->vertex(n.find_pin("g2/B"));
    const std::size_t before = g->out_edges(z).size();
    const EdgeId added = g->add_edge({.from = z, .to = b, .kind = EdgeKind::net});
    // One insertion in 27 edges stays in the overflow.
    EXPECT_EQ(g->overflow_size(), 1u);
    EXPECT_EQ(g->out_edges(z).size(), before + 1);
    EXPECT_EQ(g->out_edges(z).back(), added);
    const auto into_b = g->in_edges(b);
    EXPECT_NE(std::ranges::find(into_b, added), into_b.end());
    const EdgeId first = g->out_edges(z).front();
    g->remove_edge(first);
    // Two pending of 27: past 5 %, so compacted.
    EXPECT_EQ(g->overflow_size(), 0u);
    EXPECT_EQ(g->tombstones(), 0u);
    EXPECT_EQ(g->out_edges(z), std::vector<EdgeId>{added});
    EXPECT_TRUE(g->edges()[first].removed);
    EXPECT_EQ(g->stats().net_edges, 15u);  // one removed, one added
    g->remove_edge(first);                  // twice is harmless
    EXPECT_EQ(g->stats().net_edges, 15u);
}

// Each corner binds cells by name in its own libraries; an arc missing in
// corner 2 disables its edges there only, and is reported once per cell.
TEST(Graph, MissingArcDisablesOnlyInThatCorner)
{
    const std::string corner2 = R"(library (corner2) {
  time_unit : "1ns";
  capacitive_load_unit (1, pf);
  lu_table_template (t) { variable_1 : input_net_transition; index_1 ("0.1, 0.2"); }
  cell (INV_X1) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "!A"; }
  }
  cell (INV_X2) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "!A";
      timing () { related_pin : "A"; timing_sense : negative_unate; cell_rise (t) { values ("0.1, 0.2"); } }
    }
  }
})";
    DesignFixture f("chain", {}, {corner2});
    auto g = build(f);
    ASSERT_TRUE(g);
    const auto &libraries = f.libraries->libraries();
    ASSERT_EQ(libraries.size(), 2u);
    const le::liberty::CompiledLibrary *nldm = libraries[0].get(), *c2 = libraries[1].get();
    sta::util::MessageLog messages;
    const auto bindings = sta::graph::bind_corners(*g, g->netlist().linked_cells(), {{}, {nldm}, {c2}}, &messages);
    ASSERT_EQ(bindings.size(), 3u);
    std::size_t enabled[3] = {};
    for (std::size_t c = 0; c < 3; ++c)
        for (EdgeId e = 0; e < g->edges().size(); ++e)
            if (g->edges()[e].kind == EdgeKind::cell)
                enabled[c] += bindings[c].enabled(e);
    EXPECT_EQ(enabled[0], 4u);
    EXPECT_EQ(enabled[1], 4u);
    EXPECT_EQ(enabled[2], 1u);  // only u3 (INV_X2) keeps its arc
    const auto &n = g->netlist();
    EXPECT_EQ(bindings[2].cells[n.find_instance("u1")], c2->cell("INV_X1"));
    std::uint64_t grf004 = 0;
    for (const auto &entry : messages.counts())
        if (entry.id == "STA-GRF-004")
            grf004 = entry.count;
    EXPECT_EQ(grf004, 1u);  // INV_X1, once for its three instances
}

// The engine builds the graph once per linked netlist.
TEST(Graph, EngineKeepsTheGraph)
{
    DesignFixture f("chain");
    le::ext::ExtensionContext ctx(f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    le::ext::ReadView view = f.session.read();
    auto g = engine->graph(view);
    ASSERT_TRUE(g) << g.error().text;
    EXPECT_EQ(engine->graph(view)->get(), g->get());
    EXPECT_EQ((*g)->stats().cell_edges, 4u);
}

namespace
{
    std::uint32_t level_of(const TimingGraph &g, std::string_view pin, bool driver_side = false)
    {
        return g.level(g.vertex(g.netlist().find_pin(pin), driver_side));
    }
}

// Levels are the longest path from a source, bucketed in id order.
TEST(Levelize, Chain)
{
    DesignFixture f("chain");
    auto g = build(f);
    ASSERT_TRUE(g);
    g->levelize();
    EXPECT_TRUE(g->loop_breaks().empty());
    EXPECT_EQ(g->level_count(), 10u);
    const char *order[] = {"in", "u1/A", "u1/Z", "u2/A", "u2/Z", "u3/A", "u3/Z", "u4/A", "u4/Z", "out"};
    for (std::uint32_t l = 0; l < 10; ++l)
    {
        EXPECT_EQ(level_of(*g, order[l]), l) << order[l];
        ASSERT_EQ(g->level_vertices(l).size(), 1u);
        EXPECT_EQ(g->level_vertices(l)[0], g->vertex(g->netlist().find_pin(order[l])));
    }
}

// Check arcs don't level: a flop's D waits for its data only; reconvergent
// paths take the longest.
TEST(Levelize, Reg2Reg)
{
    DesignFixture f("reg2reg");
    auto g = build(f);
    ASSERT_TRUE(g);
    g->levelize();
    EXPECT_EQ(level_of(*g, "clk"), 0u);
    EXPECT_EQ(level_of(*g, "ckb/Z"), 2u);
    EXPECT_EQ(level_of(*g, "r1/CK"), 3u);
    EXPECT_EQ(level_of(*g, "r1/Q"), 4u);  // CK->Q; RN->Q is shorter
    EXPECT_EQ(level_of(*g, "r2/D"), 1u);
    EXPECT_EQ(level_of(*g, "g1/Z"), 6u);  // q1 and q2 at 4, g1 inputs at 5
    EXPECT_EQ(level_of(*g, "g2/A1"), 7u);
    EXPECT_EQ(level_of(*g, "g2/Z"), 8u);  // via A1, the longest
    EXPECT_EQ(level_of(*g, "r3/D"), 9u);
    EXPECT_EQ(level_of(*g, "tie/Z"), 0u);
    std::size_t total = 0;
    for (std::uint32_t l = 0; l < g->level_count(); ++l)
        total += g->level_vertices(l).size();
    EXPECT_EQ(total, g->vertices().size());
}

// A latch's D->Q edge doesn't level: Q starts from G.
TEST(Levelize, LatchDataEdgesAreSkipped)
{
    DesignFixture f("latchy");
    auto g = build(f);
    ASSERT_TRUE(g);
    g->levelize();
    EXPECT_TRUE(g->loop_breaks().empty());
    EXPECT_EQ(level_of(*g, "la/G"), 3u);  // clk, ckinv/A, ckinv/Z, la/G
    EXPECT_EQ(level_of(*g, "la/D"), 5u);  // clk, r0/CK, r0/Q, b0/A, b0/Z, la/D
    EXPECT_EQ(level_of(*g, "la/Q"), 4u);  // from G only: D->Q doesn't count
}

// The loop fixture: broken at the lowest-id edge into the lowest-id vertex
// of the loop, the same every time, and reported.
TEST(Levelize, LoopIsBrokenDeterministically)
{
    for (int round = 0; round < 3; ++round)
    {
        DesignFixture f("loop");
        auto g = build(f);
        ASSERT_TRUE(g);
        sta::util::MessageLog messages;
        g->levelize({}, &messages);
        ASSERT_EQ(g->loop_breaks().size(), 1u);
        const auto &broken = g->loop_breaks()[0];
        const auto &edge = g->edges()[broken.edge];
        EXPECT_TRUE(edge.loop_break);
        EXPECT_EQ(g->netlist().pin_name(g->vertices()[edge.from].pin), "g2/Z");
        EXPECT_EQ(g->netlist().pin_name(g->vertices()[edge.to].pin), "g1/B");
        EXPECT_EQ(broken.vertices.size(), 4u);
        ASSERT_EQ(messages.counts().size(), 1u);
        EXPECT_EQ(messages.counts()[0].id, "STA-GRF-005");
        EXPECT_EQ(level_of(*g, "g1/B"), 0u);
        EXPECT_EQ(level_of(*g, "g1/Z"), 2u);
        EXPECT_EQ(level_of(*g, "out"), 5u);
    }
}

// A disabled edge that already breaks the loop wins: nothing else breaks.
TEST(Levelize, DisabledEdgeBreaksTheLoop)
{
    DesignFixture f("loop");
    auto g = build(f);
    ASSERT_TRUE(g);
    std::vector<std::uint8_t> disabled(g->edges().size(), 0);
    const auto g2a = g->vertex(g->netlist().find_pin("g2/A"));
    for (EdgeId e : g->out_edges(g2a))
        disabled[e] = 1;  // the inverter's arc
    sta::util::MessageLog messages;
    g->levelize(disabled, &messages);
    EXPECT_TRUE(g->loop_breaks().empty());
    EXPECT_TRUE(messages.counts().empty());
    EXPECT_EQ(level_of(*g, "g2/Z"), 0u);
    EXPECT_EQ(level_of(*g, "g1/Z"), 2u);
    // Relevelizing without the disable breaks it again.
    g->levelize();
    EXPECT_EQ(g->loop_breaks().size(), 1u);
}

// Two loops sharing a vertex need two breaks, found pass by pass.
TEST(Levelize, NestedLoopsAllBreak)
{
    DesignFixture f("loops", R"(module loops (a, out);
  input a;
  output out;
  wire n1, n2, n3;
  NAND2_X1 g1 (.A(n3), .B(n2), .Z(n1));
  INV_X1 g2 (.A(n1), .Z(n2));
  BUF_X1 g3 (.A(n1), .Z(n3));
  BUF_X1 ob (.A(n1), .Z(out));
endmodule
)");
    auto g = build(f);
    ASSERT_TRUE(g);
    sta::util::MessageLog messages;
    g->levelize({}, &messages);
    EXPECT_EQ(g->loop_breaks().size(), 2u);
    // Acyclic now: every vertex has a level, and every delay edge goes up.
    for (EdgeId e = 0; e < g->edges().size(); ++e)
        if (g->is_delay_edge(e))
            EXPECT_LT(g->level(g->edges()[e].from), g->level(g->edges()[e].to));
}

// Rows of gates, more than one thread takes at a time, with and without loops: the same
// graph and levels for any thread count.
TEST(Levelize, SameForAnyThreadCount)
{
    constexpr int rows = 6000, length = 5;
    for (const bool loops : {false, true})
    {
        std::string body;
        for (int r = 0; r < rows; ++r)
        {
            const bool loop = loops && r % 1000 == 3;
            body += std::format("  wire n{0}_0, n{0}_1, n{0}_2, n{0}_3, n{0}_4;\n  NAND2_X1 g{0}_0 (.A({1}), .B({2}), .Z(n{0}_0));\n", r, r % 100 ? std::format("n{}_4", r - 1) : "a",
                                loop ? std::format("n{}_3", r) : "a");
            for (int k = 1; k < length; ++k)
                body += std::format("  INV_X1 g{0}_{1} (.A(n{0}_{2}), .Z(n{0}_{1}));\n", r, k, k - 1);
        }
        DesignFixture f("rows", "module rows (a, out);\n  input a;\n  output out;\n" + body + "  BUF_X1 last (.A(n5999_4), .Z(out));\nendmodule\n");
        auto alone = build(f);
        ASSERT_TRUE(alone);
        ASSERT_GT(alone->netlist().instances().size(), 30000u);
        alone->levelize();
        EXPECT_EQ(alone->loop_breaks().size(), loops ? 6u : 0u);
        for (EdgeId e = 0; e < alone->edges().size(); ++e)
            if (alone->is_delay_edge(e))
                ASSERT_LT(alone->level(alone->edges()[e].from), alone->level(alone->edges()[e].to));
        // A level is no higher than the longest path to it.
        for (VertexId v = 0; v < alone->vertices().size(); ++v)
        {
            std::uint32_t level = 0;
            for (EdgeId e : alone->in_edges(v))
                if (alone->is_delay_edge(e))
                    level = std::max(level, alone->level(alone->edges()[e].from) + 1);
            ASSERT_EQ(alone->level(v), level);
        }
        for (const int threads : {2, 8})
        {
            sta::util::Executor executor(threads);
            auto g = TimingGraph::build(alone->netlist_ptr(), &executor);
            g->levelize({}, nullptr, &executor);
            ASSERT_EQ(g->vertices().size(), alone->vertices().size());
            ASSERT_EQ(g->edges().size(), alone->edges().size());
            ASSERT_EQ(g->checks().size(), alone->checks().size());
            for (EdgeId e = 0; e < g->edges().size(); ++e)
            {
                const auto &x = g->edges()[e], &y = alone->edges()[e];
                ASSERT_EQ(std::tuple(x.from, x.to, x.kind, x.arc, x.loop_break), std::tuple(y.from, y.to, y.kind, y.arc, y.loop_break));
            }
            ASSERT_EQ(g->level_count(), alone->level_count());
            for (std::uint32_t l = 0; l < g->level_count(); ++l)
                ASSERT_TRUE(std::ranges::equal(g->level_vertices(l), alone->level_vertices(l)));
            for (VertexId v = 0; v < g->vertices().size(); ++v)
            {
                ASSERT_EQ(g->out_edges(v), alone->out_edges(v));
                ASSERT_EQ(g->in_edges(v), alone->in_edges(v));
            }
        }
    }
}

// The engine levelizes the graph it builds, and reports loops once a mode uses it
// (ModeArcs.LoopsTheModeBreaks).
TEST(Levelize, EngineLevelizes)
{
    DesignFixture f("loop");
    le::ext::ExtensionContext ctx(f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    le::ext::ReadView view = f.session.read();
    auto g = engine->graph(view);
    ASSERT_TRUE(g);
    EXPECT_TRUE((*g)->levelized());
    EXPECT_EQ((*g)->loop_breaks().size(), 1u);
    EXPECT_TRUE(engine->messages().counts().empty()); // by mode_graph(): a mode may break them itself
}
