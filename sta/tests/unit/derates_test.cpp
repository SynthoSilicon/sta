// set_timing_derate (STA-110, plan §5.9.1): which factor each arc and check
// gets, by hand; what they do to arrivals, slack and paths; what is refused;
// and everything kept results follow. Expected times are made from the
// delays without derates, which delay calculation's own tests check.

#include "path_listing.hpp"

#include "model/analysis.hpp"
#include "sdc/writer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <format>
#include <filesystem>
#include <functional>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace sta::test;

    constexpr PathUse clock_use = PathUse::clock, data_use = PathUse::data;

    struct Derated : Paths
    {
        using Paths::Paths;

        std::string refused()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->slacks(view, scenario);
            return result ? "" : result.error().id + " " + result.error().text;
        }
        void undo() { ASSERT_TRUE(session.write().undo()); }

        EdgeId edge(std::string_view from, std::string_view to)
        {
            const auto network = this->network();
            const auto &graph = network->graph();
            const VertexId a = graph.vertex(graph.netlist().find_pin(from), false), b = graph.vertex(graph.netlist().find_pin(to), true);
            for (const EdgeId e : graph.out_edges(a))
                if (graph.edges()[e].to == b)
                    return e;
            ADD_FAILURE() << "no arc from " << from << " to " << to;
            return 0;
        }
        double factor(std::string_view from, std::string_view to, int mm = late, int rf = rise, PathUse use = data_use)
        {
            return arrivals()->derates().factor(edge(from, to), mm, rf, use);
        }
        double check_factor(std::string_view cell, int mm = late, int rf = rise)
        {
            const auto a = arrivals();
            return a->derates().check_factor(a->network().graph().netlist().find_instance(cell), mm, rf);
        }
        // An arc's delay as delay calculation has it.
        double raw(std::string_view from, std::string_view to, int mm, int in, int out)
        {
            const EdgeId e = edge(from, to);
            return arrivals()->delays_ptr()->edge(e).delay[mm][in][out];
        }
        Check worst(std::string_view pin, int mm)
        {
            const Slacks &s = slacks();
            const auto &graph = s.arrivals().graph();
            Check out;
            bool found = false;
            s.for_each_check(graph.vertex(graph.netlist().find_pin(pin), false),
                             [&](const Check &c)
                             {
                                 if (c.mm == mm && (!found || c.slack() < out.slack()))
                                 {
                                     out = c;
                                     found = true;
                                 }
                             });
            EXPECT_TRUE(found) << pin;
            return out;
        }
        std::string message(std::string_view id)
        {
            std::string out;
            for (const std::string &line : engine->messages().take_output())
                if (line.contains(id))
                    out = line;
            return out;
        }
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
    const char *const clk2 = "create_clock -name clk -period 2 [get_ports clk]";
    const char *const propagated = "set_propagated_clock clk";

    // A library with one flop, called like the main library's.
    const char *const other_library = R"(library (other) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (DFF_X1) { ff (IQ, IQN) { clocked_on : "CK"; next_state : "D"; }
    pin (CK) { direction : input; clock : true; capacitance : 0.0018; }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CK"; timing_type : rising_edge; timing_sense : non_unate; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.1"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } }
    pin (D) { direction : input; capacitance : 0.0015;
      timing () { related_pin : "CK"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.05"); } fall_constraint (scalar) { values ("0.05"); } } } }
}
)";
}

// Launch clock and data late, capture clock early, and the check: by hand.
TEST(Derates, SlackByHand)
{
    Derated f("tree", tree);
    f.sdc({clk2, propagated});
    for (int mm : {early, late})
    {
        const Check plain = f.worst("r2/D", mm);
        f.sdc({"set_timing_derate -early -clock 0.9", "set_timing_derate -late -clock 1.1", "set_timing_derate -early -data 0.8",
               "set_timing_derate -late -data 1.2", "set_timing_derate -early -cell_check 0.7", "set_timing_derate -late -cell_check 1.3"});
        const double clk = mm == late ? 1.1 : 0.9, data = mm == late ? 1.2 : 0.8, capture = mm == late ? 0.9 : 1.1, check = mm == late ? 1.3 : 0.7;
        // Both transitions at r2/D, whichever is worst with derates.
        const Slacks &s = f.slacks();
        std::size_t seen = 0;
        s.for_each_check(plain.endpoint,
                         [&](const Check &c)
                         {
                             if (c.mm != mm)
                                 return;
                             ++seen;
                             const int q = 1 - c.rf;
                             const double shared = f.raw("clk", "c0/A", mm, rise, rise) + f.raw("c0/A", "c0/Z", mm, rise, rise);
                             const double launch = shared + f.raw("c0/Z", "c1/A", mm, rise, rise) + f.raw("c1/A", "c1/Z", mm, rise, rise) + f.raw("c1/Z", "r1/CK", mm, rise, rise);
                             const double path = f.raw("r1/CK", "r1/Q", mm, rise, q) + f.raw("r1/Q", "u/A", mm, q, q) + f.raw("u/A", "u/Z", mm, q, c.rf) +
                                                 f.raw("u/Z", "r2/D", mm, c.rf, c.rf);
                             const int cm = 1 - mm;
                             const double caught = f.raw("clk", "c0/A", cm, rise, rise) + f.raw("c0/A", "c0/Z", cm, rise, rise) + f.raw("c0/Z", "c2/A", cm, rise, rise) +
                                                   f.raw("c2/A", "c2/Z", cm, rise, rise) + f.raw("c2/Z", "r2/CK", cm, rise, rise);
                             EXPECT_GT(launch, 0);
                             expect_near(c.arrival, clk * launch + data * path);
                             expect_near(c.clock_arrival, capture * caught);
                             EXPECT_EQ(c.derate, check);
                             expect_near(c.required, c.relation + capture * caught + (mm == late ? -c.value : c.value));
                             // The required time kept at the launching flop's output agrees.
                             const auto &data_ = s.arrivals();
                             const VertexId out = data_.graph().vertex(data_.graph().netlist().find_pin("r1/Q"), true);
                             expect_near(s.slack(out, mm, q), c.slack());
                         });
        EXPECT_EQ(seen, 2u);
        const Check derated = f.worst("r2/D", mm);
        EXPECT_LT(derated.slack(), plain.slack());
        // The check's value is the library's times its derate.
        const double value = derated.value;
        STA_DELETE(f, derate, derates, all_objects);
        const Slacks &again = f.slacks();
        again.for_each_check(derated.endpoint,
                             [&](const Check &c)
                             {
                                 if (c.mm == mm && c.rf == derated.rf)
                                 {
                                     EXPECT_EQ(c.derate, 1);
                                     expect_near(value, check * c.value);
                                 }
                             });
        expect_near(f.worst("r2/D", mm).slack(), plain.slack());
    }
}

TEST(Derates, KindsTransitionsAndPaths)
{
    Derated f("tree", tree);
    f.sdc({clk2, propagated});
    EXPECT_EQ(f.factor("u/A", "u/Z"), 1);
    // Without a kind: delays, not checks; without -early or -late, or a path: both.
    f.sdc({"set_timing_derate 1.5"});
    for (int mm : {early, late})
        for (PathUse use : {clock_use, data_use})
        {
            EXPECT_EQ(f.factor("u/A", "u/Z", mm, fall, use), 1.5);
            EXPECT_EQ(f.factor("u/Z", "r2/D", mm, fall, use), 1.5);
        }
    EXPECT_EQ(f.check_factor("r2"), 1);
    STA_DELETE(f, derate, derates, all_objects);
    f.sdc({"set_timing_derate -late -cell_delay -rise 1.1", "set_timing_derate -late -net_delay -data 1.2", "set_timing_derate -early -cell_check -fall 0.9"});
    EXPECT_EQ(f.factor("u/A", "u/Z", late, rise), 1.1); // the output's transition
    EXPECT_EQ(f.factor("u/A", "u/Z", late, fall), 1);
    EXPECT_EQ(f.factor("u/A", "u/Z", early, rise), 1);
    EXPECT_EQ(f.factor("u/Z", "r2/D", late, fall, data_use), 1.2);
    EXPECT_EQ(f.factor("u/Z", "r2/D", late, fall, clock_use), 1);
    EXPECT_EQ(f.check_factor("r2", early, fall), 0.9);
    EXPECT_EQ(f.check_factor("r2", early, rise), 1);
    EXPECT_EQ(f.check_factor("r2", late, fall), 1);
    // A later setting replaces an earlier one only in the cases it covers.
    STA_DELETE(f, derate, derates, all_objects);
    f.sdc({"set_timing_derate -late 1.1", "set_timing_derate -late -clock 1.05"});
    EXPECT_EQ(f.factor("u/A", "u/Z", late, rise, clock_use), 1.05);
    EXPECT_EQ(f.factor("u/A", "u/Z", late, rise, data_use), 1.1);
    f.sdc({"set_timing_derate -late 1.2"});
    EXPECT_EQ(f.factor("u/A", "u/Z", late, rise, clock_use), 1.2);
    // -static is every delay without crosstalk; -dynamic is crosstalk's alone.
    STA_DELETE(f, derate, derates, all_objects);
    f.sdc({"set_timing_derate -late -dynamic 3"});
    EXPECT_EQ(f.factor("u/A", "u/Z"), 1);
    EXPECT_EQ(f.refused(), "");
    f.sdc({"set_timing_derate -late -static 1.3"});
    EXPECT_EQ(f.factor("u/A", "u/Z"), 1.3);
    f.sdc({"set_timing_derate -late -static -dynamic 1.4"});
    EXPECT_EQ(f.factor("u/A", "u/Z"), 1.4);
}

// Cell, library cell, innermost block, outer block, design; net, block, design.
// The order the commands come in doesn't matter.
TEST(Derates, Precedence)
{
    Derated f("hier");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]"});
    const auto inv = [&](const char *block) { return f.factor(std::string(block) + "/u_leaf/u_inv/A", std::string(block) + "/u_leaf/u_inv/Z"); };
    f.sdc({"set_timing_derate -late 1.6 [get_cells u_mid1/u_leaf/u_inv]", "set_timing_derate -late 1.5 [get_lib_cells INV_X1]",
           "set_timing_derate -late 1.4 [get_cells u_mid1/u_leaf]", "set_timing_derate -late 1.3 [get_cells u_mid1]", "set_timing_derate -late 1.2"});
    EXPECT_EQ(inv("u_mid1"), 1.6);
    EXPECT_EQ(inv("u_mid2"), 1.5);
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z"), 1.5);
    EXPECT_EQ(f.factor("u_mid1/u_leaf/u_ff/CK", "u_mid1/u_leaf/u_ff/Q"), 1.4);
    EXPECT_EQ(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1.3);
    EXPECT_EQ(f.factor("u_mid2/u_buf/A", "u_mid2/u_buf/Z"), 1.2);
    EXPECT_EQ(inv("u_mid1"), 1.6);
    EXPECT_EQ(f.arrivals()->derates().factor(f.edge("u_mid1/u_leaf/u_inv/A", "u_mid1/u_leaf/u_inv/Z"), early, rise, data_use), 1);
    // Nets inside a block; one that leaves it belongs to the outside.
    EXPECT_EQ(f.factor("u_mid1/u_leaf/u_inv/Z", "u_mid1/u_leaf/u_ff/D"), 1.4);
    EXPECT_EQ(f.factor("u_mid1/u_leaf/u_ff/Q", "u_mid1/u_buf/A"), 1.3);
    EXPECT_EQ(f.factor("u_mid1/u_buf/Z", "u_out/A"), 1.2);
    f.sdc({"set_timing_derate -late 1.7 [get_nets {u_mid1/n1 m1}]"});
    EXPECT_EQ(f.factor("u_mid1/u_leaf/u_ff/Q", "u_mid1/u_buf/A"), 1.7);
    EXPECT_EQ(f.factor("u_mid1/u_buf/Z", "u_out/A"), 1.7);
    // The closest setting counts case by case.
    f.sdc({"set_timing_derate -late -clock 1.9 [get_cells u_mid1/u_leaf/u_inv]"});
    STA_DELETE(f, derate, derates, all_objects);
    f.sdc({"set_timing_derate -late 1.2",
           "set_timing_derate -late -clock 1.9 [get_cells u_out]", "set_timing_derate -late -cell_check 1.8 [get_cells u_mid2]"});
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z", late, rise, clock_use), 1.9);
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z", late, rise, data_use), 1.2);
    EXPECT_EQ(f.check_factor("u_mid2/u_leaf/u_ff"), 1.8);
    EXPECT_EQ(f.check_factor("u_mid1/u_leaf/u_ff"), 1);
    // The design and an object in one command.
    STA_DELETE(f, derate, derates, all_objects);
    f.sdc({"set_timing_derate -late 1.1 [concat [get_cells u_out] [current_design]]", "set_timing_derate -late 1.4 [get_lib_cells INV_X1]"});
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z"), 1.1);
    EXPECT_EQ(inv("u_mid1"), 1.4);
    EXPECT_EQ(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1.1);
}

TEST(Derates, Increments)
{
    Derated f("hier");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_timing_derate -late -increment 0.02", "set_timing_derate -late 1.1"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.12, 1e-12);
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z", early), 1);
    f.sdc({"set_timing_derate -late -increment 0.03 [get_cells u_out]", "set_timing_derate -late -increment -0.01 [get_lib_cells INV_X1]"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.14, 1e-12);
    // To another base.
    f.sdc({"set_timing_derate -late 1.3 [get_cells u_out]"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.34, 1e-12);
    EXPECT_NEAR(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1.12, 1e-12);
    // The same command again adds to the old; a cell named twice in one counts once.
    f.sdc({"set_timing_derate -late -increment 0.03 [get_cells u_out]"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.37, 1e-12);
    f.sdc({"set_timing_derate -late -increment 0.05 [get_cells {u_mid1/u_buf u_mid1/u_buf}]"});
    EXPECT_NEAR(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1.17, 1e-12);
    EXPECT_EQ(f.refused(), "");
    f.sdc({"set_timing_derate -late -increment -2 [get_cells u_out]"});
    const std::string text = f.refused();
    EXPECT_TRUE(text.starts_with("STA-SRC-019") && text.contains("add up to 0 or less, first u_out")) << text;
    f.undo();
    EXPECT_EQ(f.refused(), "");
    for (const char *command : {"set_timing_derate -late -0.1", "set_timing_derate -late inf", "set_timing_derate -late -increment inf"})
        EXPECT_FALSE(f.error(command).empty()) << command;
    // An increment that stops being one must be a valid derate.
    le::ext::WriteView view = f.session.write("update");
    for (const auto id : view.root().get_sta_mode_derates(f.mode))
        if (const auto *d = view.root().get_sta_derate(id); d->increment && d->value < 0)
        {
            EXPECT_FALSE(view.update_sta_derate(id, {.increment = false}));
        }
}

// A library cell's derate counts in every corner's library, unless one names
// that corner's own.
TEST(Derates, LibraryCells)
{
    Derated f("tree", tree, {other_library});
    f.sdc({clk2});
    const auto corner = [&](std::vector<std::string> late_libraries, std::vector<std::string> early_libraries)
    {
        le::ext::WriteView view = f.session.write("corner");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner,
                                           {.library_names = std::move(late_libraries), .early_library_names = std::move(early_libraries)}));
    };
    const auto flop = [&](int mm) { return f.factor("r1/CK", "r1/Q", mm); };
    corner({"sta_tt_0p9v"}, {});
    f.sdc({"set_timing_derate 1.2 [get_lib_cells sta_tt_0p9v/DFF_X1]"});
    EXPECT_EQ(flop(late), 1.2);
    corner({"other"}, {});
    EXPECT_EQ(flop(late), 1.2);
    f.sdc({"set_timing_derate 1.4 [get_lib_cells other/DFF_X1]"});
    EXPECT_EQ(flop(late), 1.4);
    corner({"sta_tt_0p9v"}, {});
    EXPECT_EQ(flop(late), 1.2);
    EXPECT_EQ(flop(early), 1.2);
    corner({"sta_tt_0p9v"}, {"other"});
    EXPECT_EQ(flop(late), 1.2);
    EXPECT_EQ(flop(early), 1.4);
}

// What STA can't apply is an error that says what, not a slack without it.
TEST(Derates, Refuses)
{
    Derated f("hier");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]"});
    const auto refuses = [&](const char *command, const char *what)
    {
        f.sdc({command});
        const std::string text = f.refused();
        EXPECT_TRUE(text.starts_with("STA-SRC-019") && text.contains(what)) << command << ": " << text;
        f.undo();
        EXPECT_EQ(f.refused(), "") << command;
    };
    for (const char *flag : {"-min_period", "-min_pulse_width", "-aocvm_guardband", "-pocvm_guardband", "-pocvm_coefficient_scale_factor",
                             "-pocvm_subtract_sigma_factor_from_nominal"})
        refuses(std::format("set_timing_derate -late {} 1.1", flag).c_str(), std::format("set_timing_derate {} (t.sdc:1)", flag).c_str());
    refuses("set_timing_derate -late -clock -cell_check 1.1", "-cell_check with -clock");
    refuses("set_timing_derate -late -data -cell_delay -cell_check 1.1", "-cell_check with -data");
    refuses("set_timing_derate -late 1.1 [get_pins u_out/A]", "on pins");
    refuses("set_timing_derate -late -net_delay 1.1 [get_cells u_out]", "-net_delay on cells");
    refuses("set_timing_derate -late -net_delay 1.1 [get_lib_cells INV_X1]", "-net_delay on cells");
    refuses("set_timing_derate -late -cell_delay 1.1 [get_nets m1]", "-cell_delay on nets");
    refuses("set_timing_derate -late -cell_check 1.1 [get_nets m1]", "-cell_check on nets");
    // All of them at once.
    f.sdc({"set_timing_derate -late -min_period 1.1", "set_timing_derate -late 1.1 [get_pins u_out/A]"});
    const std::string text = f.refused();
    EXPECT_TRUE(text.contains("-min_period") && text.contains("on pins")) << text;
    STA_DELETE(f, derate, derates, all_objects);
    f.sdc({"set_timing_derate -net_delay 1.1 [get_cells u_mid1]", "set_timing_derate -clock -data -cell_check 1.1"});
    EXPECT_EQ(f.refused(), "");
}

// An empty or vanished list of objects never means the design.
TEST(Derates, LostObjects)
{
    Derated f("hier");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]"});
    EXPECT_EQ(f.error("set_timing_derate -late 1.1 {}"), "STA-SDC-058");
    f.sdc({"set_timing_derate -late 1.1 [get_cells u_out]", "set_timing_derate -late 1.3 [get_cells {u_mid1/u_buf u_mid2}]"});
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z"), 1.1);
    {
        le::ext::WriteView view = f.session.write("cut");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "u_out")));
    }
    EXPECT_EQ(f.factor("u_mid1/u_leaf/u_inv/A", "u_mid1/u_leaf/u_inv/Z"), 1);
    EXPECT_EQ(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1.3);
    EXPECT_EQ(f.factor("u_mid2/u_buf/A", "u_mid2/u_buf/Z"), 1.3);
    const std::string said = f.message("STA-SRC-011");
    EXPECT_TRUE(said.contains("set_timing_derate on u_out")) << said;
    {
        le::ext::ReadView view = f.session.read();
        const std::string text = sta::sdc::write_sdc(view.root(), f.mode, sta::sdc::tokens_of(view));
        EXPECT_FALSE(text.contains("set_timing_derate -late 1.1")) << text;
        EXPECT_TRUE(text.contains("set_timing_derate -late 1.3")) << text;
    }
    f.undo();
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z"), 1.1);
}

// The paths found are every path's, with derates that differ by path, cell,
// net and transition; each is the sum of its derated delays.
TEST(Derates, PathsMatchAListing)
{
    Derated f("web", web);
    constrain(f);
    f.sdc({"set_propagated_clock [all_clocks]", "set_timing_derate -late 1.07", "set_timing_derate -early 0.91", "set_timing_derate -late -clock 1.13", "set_timing_derate -early -clock 0.83",
           "set_timing_derate -late -rise 1.31 [get_cells g1]", "set_timing_derate -late -net_delay 1.17", "set_timing_derate -early -increment -0.03 [get_lib_cells XOR2_X1]",
           "set_timing_derate -cell_check 1.19"});
    const Slacks &s = f.slacks();
    std::vector<double> expected;
    for (const Whole &w : f.all())
        expected.push_back(w.slack());
    std::ranges::sort(expected);
    PathQuery q;
    q.max_paths = q.nworst = 100000;
    std::vector<double> found;
    const auto &clocks = s.arrivals().clocks();
    for (const TimingPath &p : find_paths(s, q))
    {
        found.push_back(p.slack());
        for (std::size_t i = 1; i < p.points.size(); ++i)
        {
            const PathPoint &x = p.points[i];
            ASSERT_NE(x.edge, sta::graph::none);
            const double raw = clocks.delays_ptr()->edge(x.edge).delay[p.check.mm][p.points[i - 1].rf][x.rf];
            EXPECT_NEAR(x.incr, raw * x.derate, 1e-20);
            EXPECT_EQ(x.derate, clocks.derates().factor(x.edge, p.check.mm, x.rf, data_use));
        }
        for (const auto *way : {&p.launch_clock, &p.capture_clock})
        {
            const int mm = way == &p.launch_clock ? p.check.mm : 1 - p.check.mm;
            for (std::size_t i = 1; i < way->size(); ++i)
            {
                const PathPoint &x = (*way)[i];
                EXPECT_EQ(x.derate, clocks.derates().factor(x.edge, mm, x.rf, clock_use));
                EXPECT_NEAR(x.incr, clocks.delays_ptr()->edge(x.edge).delay[mm][(*way)[i - 1].rf][x.rf] * x.derate, 1e-20);
            }
        }
    }
    std::ranges::sort(found);
    EXPECT_GT(expected.size(), 20u);
    // The search keeps only the tightest of a cell's checks of one kind, as the listing of `web` has one of each.
    ASSERT_EQ(found.size(), expected.size());
    for (std::size_t i = 0; i < found.size(); ++i)
        EXPECT_NEAR(found[i], expected[i], 1e-18);
}

// The way from a master's source through a divider is clock path.
TEST(Derates, GeneratedClocks)
{
    Derated f("multiclock");
    f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]",
           "set_propagated_clock [all_clocks]"});
    const auto latency = [&](int mm)
    {
        const auto a = f.arrivals();
        return a->source_latency(a->network().clock("div2"), 0, mm, rise);
    };
    const double plain[2] = {latency(early), latency(late)};
    EXPECT_GT(plain[late], 0);
    f.sdc({"set_timing_derate -data 5", "set_timing_derate -late -clock 1.25", "set_timing_derate -early -clock 0.75"});
    expect_near(latency(late), 1.25 * plain[late]);
    expect_near(latency(early), 0.75 * plain[early]);
    const auto a = f.arrivals();
    const auto way = a->source_way(a->network().clock("div2"), 0, late, rise);
    ASSERT_GT(way.steps.size(), 1u);
    expect_near(way.steps.back().arrival, 1.25 * plain[late]);
    // Latencies you set aren't derated, nor an ideal clock's.
    f.sdc({"set_clock_latency -source 0.3 [get_clocks div2]"});
    expect_near(latency(late), 0.3 * ns);
}

// Input and output delays, latencies and a port's drive are taken as given.
TEST(Derates, LeavesGivenTimesAlone)
{
    Derated f("chain");
    f.sdc({"create_clock -name v -period 10", "set_clock_latency 0.4 v", "set_input_delay 1 -clock v [get_ports in]", "set_output_delay 0.5 -clock v [get_ports out]",
           "set_driving_cell -lib_cell INV_X1 [get_ports in]"});
    const auto at_port = [&]
    {
        const Slacks &s = f.slacks();
        return s.arrivals().at(vertex(s.arrivals().clocks().network(), "in")).front().v[late][rise];
    };
    const double before = at_port();
    const Check plain = f.worst("out", late);
    f.sdc({"set_timing_derate -late 2", "set_timing_derate -late -cell_check 2"});
    EXPECT_EQ(at_port(), before);
    const Check c = f.worst("out", late);
    EXPECT_EQ(c.value, plain.value);
    EXPECT_EQ(c.clock_arrival, plain.clock_arrival);
    EXPECT_GT(c.arrival, plain.arrival);
}

// Derates can make data get to a latch after it opened: then it goes on as late.
TEST(Derates, Latches)
{
    Derated f("latchy");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]", "set_input_delay 0.2 -clock clk [get_ports d]"});
    EXPECT_EQ(f.refused(), "");
    f.sdc({"set_timing_derate -late -data 40"});
    std::size_t borrowed = 0;
    for (const EndpointSlack &e : f.slacks().endpoints())
        f.slacks().for_each_check(e.endpoint, [&](const Check &c) { borrowed += c.borrowed() > 0; });
    EXPECT_GT(borrowed, 0u);
    f.undo();
    for (const EndpointSlack &e : f.slacks().endpoints())
        f.slacks().for_each_check(e.endpoint, [&](const Check &c) { EXPECT_EQ(c.borrowed(), 0); });
}

// Read, change one thing the kept factors depend on, read again; then undo it,
// redo it and undo it.
TEST(Derates, FollowEachDependency)
{
    Derated f("hier", {}, {other_library});
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]", "set_input_delay 0.2 -clock clk [get_ports d]", "set_output_delay 0.2 -clock clk [get_ports {q1 q2}]",
           "set_timing_derate -late 1.2 [get_cells u_mid1/u_buf]", "set_timing_derate -late 1.3 [get_lib_cells sta_tt_0p9v/DFF_X1]"});
    {
        le::ext::WriteView view = f.session.write("corner");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{"sta_tt_0p9v"}}));
    }
    // Every factor and every endpoint's slack.
    const auto see = [&]
    {
        std::vector<double> out;
        const Slacks &s = f.slacks();
        const auto &clocks = s.arrivals().clocks();
        for (EdgeId e = 0; e < clocks.network().graph().edges().size(); ++e)
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    for (PathUse use : {clock_use, data_use})
                        out.push_back(clocks.derates().factor(e, mm, rf, use));
        for (const EndpointSlack &e : s.endpoints())
            out.push_back(e.slack);
        for (const char *cell : {"u_mid1/u_leaf/u_ff", "u_mid2/u_leaf/u_ff"})
            for (int mm : {early, late})
                out.push_back(clocks.derates().check_factor(clocks.network().graph().netlist().find_instance(cell), mm, rise));
        return out;
    };
    const std::vector<double> base = see();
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
    follows("a new derate", sdc("set_timing_derate -late 1.1"));
    follows("a check's derate", sdc("set_timing_derate -late -cell_check 1.1"));
    follows("a block's derate", sdc("set_timing_derate -late 1.1 [get_cells u_mid2]"));
    follows("a net's derate", sdc("set_timing_derate -late 1.1 [get_nets m1]"));
    follows("no derates", [&] { STA_DELETE(f, derate, derates, all_objects); });
    // Each field of the first derate, on its own.
    const auto update = [&](le::StaDerateChanges changes)
    {
        return [&f, changes]
        {
            le::ext::WriteView view = f.session.write("update");
            const auto id = view.root().get_sta_mode_derates(f.mode).front();
            ASSERT_TRUE(view.update_sta_derate(id, changes));
        };
    };
    follows("its value", update({.value = 1.25}));
    follows("its -early or -late", update({.early_late = le::StaEarlyLate::EARLY}));
    follows("its transition", update({.rf = le::StaRiseFall::RISE}));
    follows("its -cell_check", update({.cell_check = true}));
    follows("its -clock", update({.clock = true}));
    follows("its -data", update({.data = true}));
    follows("its -dynamic", update({.dynamic_delay = true}));
    follows("its -increment", update({.increment = true}));
    follows("its cells",
            [&]
            {
                le::ext::WriteView view = f.session.write("cells");
                const auto id = view.root().get_sta_mode_derates(f.mode).front();
                ASSERT_TRUE(view.update_sta_derate(id, {.cells = std::vector{f.netlist->occurrence(f.netlist->find_instance("u_out"))}}));
            });
    follows("its nets",
            [&]
            {
                le::ext::WriteView view = f.session.write("nets");
                const auto id = view.root().get_sta_mode_derates(f.mode).front();
                ASSERT_TRUE(view.update_sta_derate(id, {.nets = std::vector{f.netlist->net_occurrence(f.netlist->find_net("m1"))}}));
            });
    follows("its objects, for the design", update({.objects = std::vector<std::string>{"[current_design]"}}));
    follows("the other's library cells",
            [&]
            {
                le::ext::WriteView view = f.session.write("lib_cells");
                const auto id = view.root().get_sta_mode_derates(f.mode).back();
                ASSERT_TRUE(view.update_sta_derate(id, {.lib_cells = std::vector<std::string>{"sta_tt_0p9v/INV_X1"}}));
            });
    // What makes it one STA can't apply: the error comes and goes.
    const le::StaDerateChanges unsupported[] = {
        {.min_period = true},
        {.min_pulse_width = true},
        {.aocvm_guardband = true},
        {.pocvm_guardband = true},
        {.pocvm_coefficient_scale_factor = true},
        {.pocvm_subtract_sigma_factor_from_nominal = true},
        {.pins = std::vector{f.netlist->pin_occurrence(f.netlist->find_pin("u_out/A"))}},
    };
    for (const le::StaDerateChanges &changes : unsupported)
    {
        SCOPED_TRACE(&changes - unsupported);
        EXPECT_EQ(f.refused(), "");
        update(changes)();
        EXPECT_TRUE(f.refused().contains("STA-SRC-019"));
        f.undo();
        EXPECT_TRUE(see() == base);
    }
    // Its kinds, on a block, which has both.
    f.sdc({"set_timing_derate -late 1.6 [get_cells u_mid2]"});
    const std::vector<double> block = see();
    for (const auto &[what, changes] : {std::pair<const char *, le::StaDerateChanges>{"-cell_delay", {.cell_delay = true}}, {"-net_delay", {.net_delay = true}}})
    {
        {
            le::ext::WriteView view = f.session.write("kind");
            ASSERT_TRUE(view.update_sta_derate(view.root().get_sta_mode_derates(f.mode).back(), changes));
        }
        EXPECT_FALSE(see() == block) << what;
        f.undo();
        EXPECT_TRUE(see() == block) << what;
    }
    // -static besides -dynamic.
    f.sdc({"set_timing_derate -late -dynamic 1.8 [get_cells u_mid2]"});
    EXPECT_TRUE(see() == block);
    {
        le::ext::WriteView view = f.session.write("static");
        ASSERT_TRUE(view.update_sta_derate(view.root().get_sta_mode_derates(f.mode).back(), {.static_delay = true}));
    }
    EXPECT_FALSE(see() == block);
    f.undo();
    f.undo();
    f.undo();
    EXPECT_TRUE(see() == base);
    follows("which came last",
            [&]
            {
                f.sdc({"set_timing_derate -late -data 1.4 [get_cells u_mid1/u_buf]"});
            });
    follows("the design's instances",
            [&]
            {
                le::ext::WriteView view = f.session.write("cut");
                ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "u_out")));
            });
    // Which library cell an instance is.
    f.sdc({"set_timing_derate -late 1.9 [get_lib_cells INV_X1]"});
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z"), 1.9);
    {
        le::ext::WriteView view = f.session.write("swap");
        const auto id = view.root().get_instance_by_name(f.schematic, "u_out");
        const auto buffer = view.root().get_design_by_name(view.root().get_library_by_name("d_hier"), "BUF_X1");
        ASSERT_TRUE(buffer.valid());
        ASSERT_TRUE(view.update_instance(id, {.reference_design = buffer}));
    }
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z"), 1);
    f.undo();
    EXPECT_EQ(f.factor("u_out/A", "u_out/Z"), 1.9);
    f.undo();
    // Naming the corner's own library beats naming the other's cell.
    f.sdc({"set_timing_derate -late 1.7 [get_lib_cells other/DFF_X1]"});
    const std::vector<double> both = see();
    EXPECT_TRUE(both == base);
    f.undo();
    // The scenario's corner, whose library has a derate of its own.
    f.sdc({"set_timing_derate -early -cell_delay 0.9 [get_lib_cells other/DFF_X1]"});
    EXPECT_EQ(f.factor("u_mid1/u_leaf/u_ff/CK", "u_mid1/u_leaf/u_ff/Q", early), 1);
    {
        le::ext::WriteView view = f.session.write("corner");
        auto data = sta::model::default_corner("second");
        data.library_names = {"other"};
        const auto corner = view.create_sta_corner(data);
        ASSERT_TRUE(corner);
        ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.corner = *corner}));
    }
    EXPECT_EQ(f.factor("u_mid1/u_leaf/u_ff/CK", "u_mid1/u_leaf/u_ff/Q", early), 0.9);
    f.undo();
    EXPECT_EQ(f.factor("u_mid1/u_leaf/u_ff/CK", "u_mid1/u_leaf/u_ff/Q", early), 1);
    // The scenario's mode.
    {
        le::ext::WriteView view = f.session.write("mode");
        ASSERT_TRUE(view.update_sta_scenario(f.scenario, {.mode = *sta::model::ensure_mode(view, "empty")}));
    }
    EXPECT_EQ(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1);
    f.undo();
    EXPECT_EQ(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1.2);
}

// Saved and reopened, and written as SDC and read back: the same slack.
TEST(Derates, SavedAndWritten)
{
    const std::vector<const char *> derates{"set_timing_derate -late 1.1 [concat [current_design] [get_cells u_out]]", "set_timing_derate -early -clock 0.9 [get_cells u_mid1]",
                                            "set_timing_derate -late -increment -0.03 [get_lib_cells INV_X1]", "set_timing_derate -late -net_delay 1.3 [get_nets m1]",
                                            "set_timing_derate -late -cell_check -rise 1.4 [get_cells u_mid2/u_leaf/u_ff]"};
    const auto constrain_hier = [](Derated &f)
    {
        f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.2 -clock clk [get_ports d]",
               "set_output_delay 0.2 -clock clk [get_ports {q1 q2}]"});
    };
    const auto slacks_of = [](const Slacks &s)
    {
        std::vector<double> out;
        for (const EndpointSlack &e : s.endpoints())
            out.push_back(e.slack);
        return out;
    };
    Derated f("hier");
    constrain_hier(f);
    const auto plain = slacks_of(f.slacks());
    for (const char *command : derates)
        f.sdc({command});
    const auto expected = slacks_of(f.slacks());
    ASSERT_FALSE(expected.empty());
    EXPECT_FALSE(expected == plain);

    Derated g("hier");
    constrain_hier(g);
    std::string text;
    {
        le::ext::ReadView view = f.session.read();
        text = sta::sdc::write_sdc(view.root(), f.mode, sta::sdc::tokens_of(view));
    }
    std::size_t lines = 0;
    for (std::size_t at = text.find("set_timing_derate"); at != std::string::npos; at = text.find("set_timing_derate", at + 1))
    {
        g.sdc({text.substr(at, text.find('\n', at) - at).c_str()});
        ++lines;
    }
    EXPECT_EQ(lines, derates.size());
    EXPECT_TRUE(slacks_of(g.slacks()) == expected) << text;

    const auto path = std::filesystem::temp_directory_path() / std::format("sta_derates_{}.led", getpid());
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
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_hier"), "hier"))));
        scenario = (*sta::model::ensure_scenarios(view)).front();
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    le::ext::ReadView view = reopened.read();
    const auto after = sta::engine(ctx)->slacks(view, scenario);
    ASSERT_TRUE(after) << after.error().text;
    EXPECT_TRUE(slacks_of(**after) == expected);
}

// Increments add up on the objects several of them name, however they are
// listed, and still do after undo, writing and reading back.
TEST(Derates, IncrementsAddUp)
{
    Derated f("hier");
    const char *const clk = "create_clock -name clk -period 2 [get_ports clk]";
    f.sdc({clk, "set_timing_derate -late -increment 0.02 [get_cells {u_out u_mid1/u_buf}]", "set_timing_derate -late -increment 0.05 [get_cells u_out]"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.07, 1e-12);
    EXPECT_NEAR(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1.02, 1e-12);
    // The same command again.
    f.sdc({"set_timing_derate -late -increment 0.05 [get_cells u_out]"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.12, 1e-12);
    f.undo();
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.07, 1e-12);
    // Library cells and hierarchical cells.
    f.sdc({"set_timing_derate -late -increment 0.1 [concat [get_lib_cells {INV_X1 BUF_X1}] [get_cells u_mid2]]",
           "set_timing_derate -late -increment 0.2 [get_lib_cells INV_X1]", "set_timing_derate -late -increment 0.3 [get_cells u_mid2]"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.37, 1e-12);
    EXPECT_NEAR(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z"), 1.12, 1e-12);
    EXPECT_NEAR(f.factor("u_mid2/u_buf/A", "u_mid2/u_buf/Z"), 1.5, 1e-12);
    // The design's, with cells or alone.
    f.sdc({"set_timing_derate -early -increment -0.1 [concat [current_design] [get_cells u_out]]", "set_timing_derate -early -increment -0.2",
           "set_timing_derate -early -increment -0.05"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z", early), 0.55, 1e-12);
    EXPECT_NEAR(f.factor("u_mid1/u_buf/A", "u_mid1/u_buf/Z", early), 0.65, 1e-12);
    // A later base derate replaces the base only.
    f.sdc({"set_timing_derate -late 1.2 [get_cells u_out]", "set_timing_derate -late 1.1 [get_cells u_out]"});
    EXPECT_NEAR(f.factor("u_out/A", "u_out/Z"), 1.47, 1e-12);

    std::string text;
    {
        le::ext::ReadView view = f.session.read();
        text = sta::sdc::write_sdc(view.root(), f.mode, sta::sdc::tokens_of(view));
    }
    Derated g("hier");
    g.sdc({clk});
    for (std::size_t at = text.find("set_timing_derate"); at != std::string::npos; at = text.find("set_timing_derate", at + 1))
        g.sdc({text.substr(at, text.find('\n', at) - at).c_str()});
    for (const char *cell : {"u_out", "u_mid1/u_buf", "u_mid2/u_buf"})
        for (int mm : {early, late})
        {
            const std::string from = std::format("{}/A", cell), to = std::format("{}/Z", cell);
            EXPECT_NEAR(g.factor(from, to, mm), f.factor(from, to, mm), 1e-12) << to << text;
        }
}
