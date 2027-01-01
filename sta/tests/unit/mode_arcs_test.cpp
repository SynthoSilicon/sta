// Case analysis and disabled arcs (STA-061, plan §5.8.3): constants through
// Liberty functions, ties and three-state buses, the arcs and checks they
// block, set_disable_timing's kinds of object, loops a mode breaks itself,
// and what each result follows.

#include "search_fixture.hpp"

#include "model/analysis.hpp"
#include "search/mode_arcs.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;

    constexpr Passes positive = pass_bit(rise, rise) | pass_bit(fall, fall);
    constexpr Passes negative = pass_bit(rise, fall) | pass_bit(fall, rise);

    struct Modes : Clocks
    {
        using Clocks::Clocks;

        ModeGraph arcs()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->mode_graph(view, mode);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return result ? *result : ModeGraph{};
        }
    };

    sta::graph::VertexId vertex(const ModeGraph &m, std::string_view pin)
    {
        const Index p = m.graph->netlist().find_pin(pin);
        EXPECT_NE(p, sta::netlist::none) << pin;
        return m.graph->vertex(p, true);
    }

    std::vector<sta::graph::EdgeId> edges(const ModeGraph &m, std::string_view from, std::string_view to)
    {
        std::vector<sta::graph::EdgeId> out;
        const auto v = vertex(m, to);
        m.graph->for_each_out(m.graph->vertex(m.graph->netlist().find_pin(from), false),
                              [&](sta::graph::EdgeId e)
                              {
                                  if (m.graph->edges()[e].to == v)
                                      out.push_back(e);
                              });
        EXPECT_FALSE(out.empty()) << from << " -> " << to;
        return out;
    }

    // What the edges between two pins pass, together.
    int passes(const ModeGraph &m, std::string_view from, std::string_view to)
    {
        int out = 0;
        for (auto e : edges(m, from, to))
            out |= m.arcs->passes(e);
        return out;
    }

    // -1: not constant.
    int value(const ModeGraph &m, std::string_view pin)
    {
        const auto x = m.arcs->value(vertex(m, pin));
        return x ? *x : -1;
    }

    int disabled_checks(const ModeGraph &m, std::string_view pin)
    {
        int out = 0;
        for (std::uint32_t c : m.graph->checks_at(m.graph->vertex(m.graph->netlist().find_pin(pin), false)))
            out += m.arcs->check_disabled(c);
        return out;
    }

    // s inverts into a NAND, a mux and an XOR, then a flop.
    const char *const gates = R"(
module gates (s, a, b, clk, o1, o2, o3, q);
  input s, a, b, clk;
  output o1, o2, o3, q;
  wire sn;
  INV_X1 i (.A(s), .Z(sn));
  NAND2_X1 g (.A(sn), .B(a), .Z(o1));
  MUX2_X1 m (.I0(a), .I1(b), .S(s), .Z(o2));
  XOR2_X1 x (.A(a), .B(s), .Z(o3));
  DFF_X1 r (.D(o1), .CK(clk), .Q(q));
endmodule
)";
}

TEST(ModeArcs, NothingSet)
{
    Modes f("gates", gates);
    const ModeGraph m = f.arcs();
    EXPECT_EQ(value(m, "s"), -1);
    EXPECT_EQ(passes(m, "m/I0", "m/Z"), pass_all);
    EXPECT_EQ(passes(m, "s", "i/A"), positive);
    EXPECT_EQ(disabled_checks(m, "r/D"), 0);
    // The design's own graph, not a copy.
    le::ext::ReadView view = f.session.read();
    EXPECT_EQ(m.graph, *f.engine->graph(view));
}

TEST(ModeArcs, ConstantsThroughLogic)
{
    Modes f("gates", gates);
    f.sdc({"set_case_analysis 1 [get_ports s]"});
    ModeGraph m = f.arcs();
    EXPECT_EQ(value(m, "i/A"), 1);
    EXPECT_EQ(value(m, "i/Z"), 0);
    EXPECT_EQ(value(m, "g/Z"), 1);
    EXPECT_EQ(value(m, "o1"), 1);
    EXPECT_EQ(passes(m, "g/B", "g/Z"), 0);
    EXPECT_EQ(passes(m, "a", "g/B"), positive); // the input itself still switches
    EXPECT_EQ(passes(m, "g/Z", "o1"), 0);
    // The mux picks b; a no longer matters.
    EXPECT_EQ(passes(m, "m/I0", "m/Z"), 0);
    EXPECT_EQ(passes(m, "m/I1", "m/Z") & positive, positive);
    EXPECT_EQ(passes(m, "m/S", "m/Z"), 0);
    // XOR with 1 inverts.
    EXPECT_EQ(passes(m, "x/A", "x/Z"), negative);
    // A constant at a flop's input isn't its output's; its checks go.
    EXPECT_EQ(value(m, "r/Q"), -1);
    EXPECT_EQ(disabled_checks(m, "r/D"), 2);

    f.sdc({"set_case_analysis 0 [get_ports s]"});
    m = f.arcs();
    EXPECT_EQ(value(m, "i/Z"), 1);
    EXPECT_EQ(value(m, "g/Z"), -1);
    EXPECT_EQ(passes(m, "g/B", "g/Z"), negative);
    EXPECT_EQ(passes(m, "m/I1", "m/Z"), 0);
    EXPECT_NE(passes(m, "m/I0", "m/Z"), 0);
    EXPECT_EQ(passes(m, "x/A", "x/Z"), positive);
    EXPECT_EQ(disabled_checks(m, "r/D"), 0);
}

// The user's value replaces what drives the pin; set_logic_dc makes it
// unknown; rising and falling leave one transition.
TEST(ModeArcs, CaseOnAnInnerPin)
{
    Modes f("gates", gates);
    f.sdc({"set_case_analysis 1 [get_ports s]", "set_case_analysis 1 [get_pins i/Z]"});
    ModeGraph m = f.arcs();
    EXPECT_EQ(value(m, "g/A"), 1);
    EXPECT_EQ(value(m, "g/Z"), -1);
    f.sdc({"set_logic_dc [get_pins i/Z]"});
    m = f.arcs();
    EXPECT_EQ(value(m, "g/A"), -1);
    EXPECT_NE(passes(m, "g/B", "g/Z"), 0);
    f.sdc({"set_case_analysis rising [get_pins m/I1]"});
    m = f.arcs();
    EXPECT_EQ(passes(m, "b", "m/I1"), int(pass_bit(rise, rise)));
    EXPECT_EQ(passes(m, "m/I1", "m/Z") & (pass_bit(fall, rise) | pass_bit(fall, fall)), 0);
    EXPECT_TRUE(m.arcs->makes(vertex(m, "m/I1"), rise));
    EXPECT_FALSE(m.arcs->makes(vertex(m, "m/I1"), fall));
    f.sdc({"set_case_analysis falling [get_pins m/I1]"});
    EXPECT_EQ(passes(f.arcs(), "b", "m/I1"), int(pass_bit(fall, fall)));
}

// A tie cell needs no SDC; preset and clear arcs pass nothing unless the
// option says so.
TEST(ModeArcs, TiesAndClears)
{
    Modes f("reg2reg");
    const ModeGraph m = f.arcs();
    EXPECT_EQ(value(m, "g2/A2"), 1);
    EXPECT_EQ(passes(m, "g2/A2", "g2/Z"), 0);
    EXPECT_EQ(passes(m, "g2/A1", "g2/Z"), negative);
    EXPECT_EQ(passes(m, "r1/RN", "r1/Q"), 0);
    EXPECT_NE(passes(m, "r1/CK", "r1/Q"), 0);
    EXPECT_EQ(disabled_checks(m, "r1/RN"), 0);

    // The arcs kept for the mode follow the option.
    auto option = [&](const char *value)
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "async_pin_to_output_paths", value));
    };
    auto clears = [&] { return passes(f.arcs(), "r1/RN", "r1/Q"); };
    option("true");
    EXPECT_NE(clears(), 0);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(clears(), 0);
    ASSERT_TRUE(f.session.write().redo());
    EXPECT_NE(clears(), 0);
    // Constants and set_disable_timing still block them.
    f.sdc({"set_disable_timing -from RN -to Q [get_cells r1]"});
    EXPECT_EQ(clears(), 0);
    EXPECT_NE(passes(f.arcs(), "r3/RN", "r3/Q"), 0);
    f.sdc({"set_case_analysis 1 [get_ports rst_n]"});
    EXPECT_EQ(passes(f.arcs(), "r3/RN", "r3/Q"), 0);
    STA_DELETE(f, case_analysis, case_analyses, on("rst_n"));
    option("false");
    EXPECT_EQ(passes(f.arcs(), "r3/RN", "r3/Q"), 0);
}

// A register that clears itself is a loop only when its clear arc is timed.
TEST(ModeArcs, SelfClearingRegister)
{
    Modes f("selfclear", R"(
module selfclear (clk, d, q);
  input clk, d;
  output q;
  wire n;
  DFFR_X1 r (.D(d), .CK(clk), .RN(n), .Q(q));
  INV_X1 i (.A(q), .Z(n));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]"});
    EXPECT_TRUE(f.arcs().graph->loop_breaks().empty());
    EXPECT_EQ(f.reported("STA-GRF-005"), 0u);
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "async_pin_to_output_paths", "true"));
    }
    EXPECT_EQ(f.arcs().graph->loop_breaks().size(), 1u);
    EXPECT_EQ(f.reported("STA-GRF-005"), 1u);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_TRUE(f.arcs().graph->loop_breaks().empty());
}

TEST(ModeArcs, ThreeStateBus)
{
    Modes f("tristate");
    f.sdc({"set_case_analysis 0 [get_ports en_b]"});
    ModeGraph m = f.arcs();
    EXPECT_EQ(passes(m, "tb/A", "tb/Z"), 0);
    EXPECT_NE(passes(m, "ta/A", "ta/Z"), 0);
    EXPECT_EQ(value(m, "ob/A"), -1);
    // Only ta drives: its constant is the bus's.
    f.sdc({"set_case_analysis 1 [get_ports en_a]", "set_case_analysis 1 [get_ports a]"});
    m = f.arcs();
    EXPECT_EQ(value(m, "ob/A"), 1);
    EXPECT_EQ(value(m, "out"), 1);
    // Both drive, and disagree.
    f.sdc({"set_case_analysis 1 [get_ports en_b]", "set_case_analysis 0 [get_ports b]"});
    m = f.arcs();
    EXPECT_EQ(value(m, "ta/Z"), 1);
    EXPECT_EQ(value(m, "tb/Z"), 0);
    EXPECT_EQ(value(m, "ob/A"), -1);
    f.sdc({"set_case_analysis 1 [get_ports b]"});
    EXPECT_EQ(value(f.arcs(), "ob/A"), 1);
}

// Only the arc whose `when` can hold is left.
TEST(ModeArcs, WhenConditions)
{
    const std::string lib = R"(library (whens) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  lu_table_template (t) { variable_1 : total_output_net_capacitance; index_1 ("0.0, 1.0"); }
  cell (WHEN_X1) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (B) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "A ^ B";
      timing () { related_pin : "A"; when : "B"; sdf_cond : "B"; timing_sense : negative_unate; cell_rise (t) { values ("0.1, 0.2"); } cell_fall (t) { values ("0.1, 0.2"); } }
      timing () { related_pin : "A"; when : "!B"; sdf_cond : "!B"; timing_sense : positive_unate; cell_rise (t) { values ("0.3, 0.4"); } cell_fall (t) { values ("0.3, 0.4"); } }
    }
  }
})";
    const std::string text = R"(
module WHEN_X1 (A, B, Z);
  input A, B;
  output Z;
endmodule
module whens (a, b, z);
  input a, b;
  output z;
  WHEN_X1 w (.A(a), .B(b), .Z(z));
endmodule
)";
    Modes f("whens", text, {lib});
    auto left = [&]
    {
        std::vector<std::string> out;
        const ModeGraph m = f.arcs();
        const auto &cell = *m.graph->netlist().instances()[m.graph->netlist().find_instance("w")].shape;
        for (auto e : edges(m, "w/A", "w/Z"))
            if (!m.arcs->disabled(e))
                out.push_back(cell.arcs[static_cast<std::size_t>(m.graph->edges()[e].arc)].when);
        return out;
    };
    EXPECT_EQ(left().size(), 2u);
    f.sdc({"set_case_analysis 1 [get_ports b]"});
    EXPECT_EQ(left(), std::vector<std::string>{"B"});
    f.sdc({"set_case_analysis 0 [get_ports b]"});
    EXPECT_EQ(left(), std::vector<std::string>{"!B"});
}

TEST(ModeArcs, DisableTiming)
{
    auto with = [](const char *command)
    {
        auto f = std::make_unique<Modes>("gates", gates);
        f->sdc({command});
        return f;
    };
    {
        auto f = with("set_disable_timing [get_ports a]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(passes(m, "a", "g/B"), 0);
        EXPECT_EQ(passes(m, "a", "x/A"), 0);
        EXPECT_NE(passes(m, "b", "m/I1"), 0);
    }
    {
        auto f = with("set_disable_timing [get_pins m/Z]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(passes(m, "m/I0", "m/Z"), 0);
        EXPECT_EQ(passes(m, "m/S", "m/Z"), 0);
        EXPECT_EQ(passes(m, "m/Z", "o2"), 0);
    }
    {
        auto f = with("set_disable_timing [get_pins r/CK]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(passes(m, "r/CK", "r/Q"), 0);
        EXPECT_EQ(disabled_checks(m, "r/D"), 2);
    }
    {
        auto f = with("set_disable_timing -from A -to Z [get_cells g]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(passes(m, "g/A", "g/Z"), 0);
        EXPECT_NE(passes(m, "g/B", "g/Z"), 0);
    }
    {
        auto f = with("set_disable_timing -from CK -to D [get_cells r]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(disabled_checks(m, "r/D"), 2);
        EXPECT_NE(passes(m, "r/CK", "r/Q"), 0);
    }
    {
        auto f = with("set_disable_timing [get_cells r]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(disabled_checks(m, "r/D"), 2);
        EXPECT_EQ(passes(m, "r/CK", "r/Q"), 0);
        EXPECT_NE(passes(m, "g/Z", "r/D"), 0); // nets aren't the cell's
    }
    {
        auto f = with("set_disable_timing [get_lib_cells XOR2_X1]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(passes(m, "x/A", "x/Z"), 0);
        EXPECT_EQ(passes(m, "x/B", "x/Z"), 0);
        EXPECT_NE(passes(m, "m/S", "m/Z"), 0);
    }
    {
        auto f = with("set_disable_timing -from S -to Z [get_lib_cells MUX2_X1]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(passes(m, "m/S", "m/Z"), 0);
        EXPECT_NE(passes(m, "m/I0", "m/Z"), 0);
    }
    {
        auto f = with("set_disable_timing [get_lib_pins NAND2_X1/B]");
        const ModeGraph m = f->arcs();
        EXPECT_EQ(passes(m, "g/B", "g/Z"), 0);
        EXPECT_NE(passes(m, "g/A", "g/Z"), 0);
    }
}

// The mode's own disable or constant breaks a loop: no other edge is cut.
TEST(ModeArcs, LoopsTheModeBreaks)
{
    Modes f("loop");
    ModeGraph m = f.arcs();
    EXPECT_EQ(m.graph->loop_breaks().size(), 1u);
    EXPECT_EQ(f.reported("STA-GRF-005"), 1u);
    (void)f.arcs();
    f.sdc({"set_load 0.01 [get_ports out]"});
    (void)f.arcs();
    EXPECT_EQ(f.reported("STA-GRF-005"), 1u);

    f.sdc({"set_disable_timing -from A -to Z [get_cells g2]"});
    m = f.arcs();
    EXPECT_TRUE(m.graph->loop_breaks().empty());
    EXPECT_EQ(f.reported("STA-GRF-005"), 1u);
    for (sta::graph::EdgeId e = 0; e < m.graph->edges().size(); ++e)
        if (!m.arcs->disabled(e))
        {
            EXPECT_LT(m.graph->level(m.graph->edges()[e].from), m.graph->level(m.graph->edges()[e].to));
        }
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(f.arcs().graph->loop_breaks().size(), 1u);

    f.sdc({"set_case_analysis 0 [get_ports a]"});
    m = f.arcs();
    EXPECT_EQ(value(m, "g1/Z"), 1);
    EXPECT_TRUE(m.graph->loop_breaks().empty());
    EXPECT_TRUE(f.arrivals()); // delays and clocks walk the same copy
}

// Read, change one thing it depends on, read again.
TEST(ModeArcs, FollowsEachDependency)
{
    Modes f("gates", gates);
    const ModeGraph before = f.arcs();
    EXPECT_EQ(f.arcs().arcs, before.arcs);

    // A constraint that changes no arc keeps the result.
    f.sdc({"set_load 0.01 [get_ports o1]"});
    EXPECT_EQ(f.arcs().arcs, before.arcs);
    EXPECT_EQ(f.arcs().graph, before.graph);

    // A case, its value, its removal by undo, and redo.
    f.sdc({"set_case_analysis 1 [get_ports s]"});
    EXPECT_EQ(value(f.arcs(), "g/Z"), 1);
    {
        le::ext::WriteView view = f.session.write("case");
        ASSERT_TRUE(view.update_sta_case_analysis(view.root().get_sta_mode_case_analyses(f.mode).front(), {.value = le::StaCaseValue::ZERO}));
    }
    EXPECT_EQ(value(f.arcs(), "g/Z"), -1);
    EXPECT_EQ(value(f.arcs(), "i/Z"), 1);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(value(f.arcs(), "g/Z"), 1);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(value(f.arcs(), "g/Z"), -1);
    ASSERT_TRUE(f.session.write().redo());
    EXPECT_EQ(value(f.arcs(), "g/Z"), 1);

    // A disable.
    f.sdc({"set_disable_timing [get_pins m/I1]"});
    EXPECT_EQ(passes(f.arcs(), "m/I1", "m/Z"), 0);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_NE(passes(f.arcs(), "m/I1", "m/Z"), 0);

    // The netlist: the inverter the constant goes through.
    {
        le::ext::WriteView view = f.session.write("cut");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "i")));
    }
    EXPECT_EQ(value(f.arcs(), "g/Z"), -1);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(value(f.arcs(), "g/Z"), 1);

    // A forced link: another graph, with no database change.
    const ModeGraph linked = f.arcs();
    {
        le::ext::ReadView view = f.session.read();
        ASSERT_TRUE(f.engine->link(view));
    }
    EXPECT_NE(f.arcs().graph, linked.graph);
    EXPECT_EQ(value(f.arcs(), "g/Z"), 1);

    // Another mode has none of it.
    le::StaModeId other;
    {
        le::ext::WriteView view = f.session.write("mode");
        other = *sta::model::ensure_mode(view, "other");
    }
    le::ext::ReadView view = f.session.read();
    EXPECT_EQ(value(*f.engine->mode_graph(view, other), "g/Z"), -1);
    EXPECT_EQ(value(*f.engine->mode_graph(view, f.mode), "g/Z"), 1);
}

// The libraries: the same cell with another function.
TEST(ModeArcs, FollowsTheLibrary)
{
    auto lib = [](const char *function)
    {
        return std::string(R"(library (fn) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  lu_table_template (t) { variable_1 : total_output_net_capacitance; index_1 ("0.0, 1.0"); }
  cell (FN_X1) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : ")") + function + R"("; timing () { related_pin : "A"; cell_rise (t) { values ("0.1, 0.2"); } cell_fall (t) { values ("0.1, 0.2"); } } }
  }
})";
    };
    Modes f("fns", R"(
module FN_X1 (A, Z);
  input A;
  output Z;
endmodule
module fns (a, z);
  input a;
  output z;
  FN_X1 u (.A(a), .Z(z));
endmodule
)", {lib("A")});
    f.sdc({"set_case_analysis 1 [get_ports a]"});
    EXPECT_EQ(value(f.arcs(), "u/Z"), 1);
    {
        le::ext::WriteView view = f.session.write("library");
        std::vector<le::liberty::Result<le::liberty::BuildResult>> builds;
        builds.push_back(le::liberty::build_text(lib("!A"), "extra0.lib"));
        ASSERT_TRUE(le::liberty::load_libraries(view, std::move(builds), {"extra0.lib"}));
    }
    EXPECT_EQ(value(f.arcs(), "u/Z"), 0);
}

TEST(ModeArcs, ObjectsNoLongerInTheDesign)
{
    Modes f("gates", gates);
    f.sdc({"set_case_analysis 1 [get_pins i/A]", "set_disable_timing [get_cells x]"});
    (void)f.arcs();
    EXPECT_EQ(f.reported("STA-SRC-011"), 0u);
    {
        le::ext::WriteView view = f.session.write("delete");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "i")));
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "x")));
    }
    EXPECT_EQ(value(f.arcs(), "g/Z"), -1);
    EXPECT_EQ(f.reported("STA-SRC-011"), 2u);
}
