// What a kept engine says once cells are deleted: nothing about them, whatever goes over
// the design's cells, pins or nets, and otherwise what a new engine says.

#include "report_fixture.hpp"

#include "model/analysis.hpp"
#include "report/audit.hpp"
#include "report/clocks.hpp"
#include "report/constraints.hpp"
#include "report/coverage.hpp"
#include "report/crosstalk.hpp"
#include "report/depth_derates.hpp"
#include "report/failures.hpp"
#include "report/glitches.hpp"
#include "report/limits.hpp"
#include "report/net.hpp"
#include "report/paths.hpp"
#include "report/pulses.hpp"
#include "report/summary.hpp"
#include "sta/timing.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <format>
#include <string>
#include <utility>
#include <vector>

namespace
{
    using namespace sta::test;
    using Args = std::vector<std::string>;

    const char *const design = "module gone (clk, d, e, y, z);\n  input clk, d, e;\n  output y, z;\n  wire k0, k1, q0, q1, q2, n0, n1, n2, n3, n4, n5, n6;\n"
                             "  CKBUF_X1 c0 (.A(clk), .Z(k0));\n  CKBUF_X1 c1 (.A(k0), .Z(k1));\n  DFF_X1 r0 (.D(d), .CK(k0), .Q(q0));\n  DFF_X1 r1 (.D(e), .CK(k0), .Q(q1));\n"
                             "  NAND2_X1 g0 (.A(q0), .B(q1), .Z(n0));\n  INV_X1 g1 (.A(n0), .Z(n1));\n  BUF_X1 g2 (.A(n1), .Z(n2));\n  XOR2_X1 g3 (.A(n2), .B(q1), .Z(n3));\n"
                             "  BUF_X1 g4 (.A(n3), .Z(n4));\n  INV_X1 g5 (.A(q1), .Z(n5));\n  NOR2_X1 g6 (.A(n5), .B(e), .Z(n6));\n"
                             "  DFF_X1 r2 (.D(n4), .CK(k1), .Q(q2));\n  DFF_X1 r3 (.D(n6), .CK(k1), .Q(z));\n  BUF_X1 o0 (.A(q2), .Z(y));\nendmodule\n";

    struct Gone : TextReports
    {
        Gone() : TextReports("gone", design, {sized_library("strong", "X4", 0.6)})
        {
            sdc({"create_clock -name clk -period 0.3 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.05 -clock clk [get_ports d]",
                 "set_output_delay 0.05 -clock clk [get_ports y]", "set_input_transition 0.05 [all_inputs]", "set_max_transition 0.02 [current_design]",
                 "set_max_capacitance 0.001 [current_design]", "set_max_fanout 1 [current_design]", "set_timing_derate -late 1.1 [get_cells g2]",
                 "set_false_path -through [get_pins g5/Z]", "set_multicycle_path 2 -through [get_cells g3]", "set_case_analysis 0 [get_ports e]",
                 "set_disable_timing [get_cells g6]", "set_min_pulse_width 0.2 [get_cells r2]", "set_load 0.01 [all_outputs]"});
            const le::RcCornerId corner = *session.write("corner").create_rc_corner({.name = "typ"});
            coupled(corner, "n1", "g1/Z", "g2/A", "n5");
            coupled(corner, "n5", "g5/Z", "g6/A", "n1");
            option("crosstalk", "1");
            option("aocv_enabled", "1");
            le::ext::WriteView view = session.write("depths");
            EXPECT_TRUE(view.create_sta_depth_derate({.corner = view.root().get_sta_scenario(scenario)->corner, .early_late = le::StaEarlyLate::LATE, .depths = {1, 4}, .values = {1.2, 1.1}}));
        }

        // Every report, one after the other.
        std::string all()
        {
            std::string out;
            const auto add = [&](const char *what, auto report, const Args &args = {})
            {
                const le::ext::ReadView view = session.read();
                const auto made = report(*engine, view, args, date);
                out += std::format("\n== {}\n{}", what, made ? *made : made.error().id + " " + made.error().text);
                if (std::string_view(what) != "net")
                    EXPECT_TRUE(made) << what << ": " << made.error().text;
            };
            add("audit", sta::report::audit);
            add("clocks", sta::report::clocks);
            add("skew", sta::report::clock_skew);
            add("exceptions", sta::report::exceptions);
            add("constants", sta::report::constants);
            add("cut arcs", sta::report::cut_arcs);
            add("coverage", sta::report::coverage, {"-count", "100"});
            add("crosstalk", sta::report::crosstalk_nets);
            add("depths", sta::report::depth_derates);
            add("failures", sta::report::failures);
            add("glitches", sta::report::glitches, {"-with_passing", "-count", "100"});
            add("limits", sta::report::limits, {"-with_passing", "-count", "100"});
            add("net", sta::report::net, {"n1"});
            add("net before", sta::report::net, {"n0"});
            add("paths", sta::report::report_paths, {"-count", "50", "-per_endpoint", "5"});
            add("pulses", sta::report::pulses, {"-with_passing", "-count", "100"});
            add("summary", sta::report::summary);
            return out;
        }
        void as_new()
        {
            const std::string kept = all();
            const auto own = std::exchange(engine, std::make_shared<sta::Engine>(ctx.other("liberty").value()));
            EXPECT_EQ(kept, all());
            engine = own;
        }
        void take_out(const std::vector<std::pair<std::string, std::string>> &cells)
        {
            le::ext::WriteView view = session.write("take out");
            const le::Root &root = view.root();
            for (const auto &[cell, net] : cells)
            {
                ASSERT_TRUE(view.delete_instance(root.get_instance_by_name(schematic, cell)));
                if (!net.empty())
                {
                    ASSERT_TRUE(view.delete_net(root.get_net_by_name(schematic, net)));
                }
            }
        }

    private:
        void coupled(le::RcCornerId corner, const std::string &net, const std::string &from, const std::string &to, const std::string &other)
        {
            le::ext::WriteView view = session.write("extract");
            le::NetParasiticsId neighbour;
            for (const le::NetParasiticsId id : view.root().get_rc_corner_net_parasitics(corner))
                if (view.root().get_net_parasitics(id)->net == netlist->net_occurrence(netlist->find_net(other)))
                    neighbour = id;
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t x = rc.add_node(), y = rc.add_node();
            rc.add_pin(x, netlist->pin_occurrence(netlist->find_pin(from)));
            rc.add_pin(y, netlist->pin_occurrence(netlist->find_pin(to)));
            rc.add_resistor(x, y, 400);
            rc.add_capacitor(y, 3e-15);
            rc.add_coupling(y, neighbour, 0, 6e-15);
            ASSERT_TRUE(rc.create(view, corner, netlist->net_occurrence(netlist->find_net(net)), "mock"));
        }
    };
}

TEST(DeletedCells, ReportsAreThoseOfANewEngine)
{
    Gone f;
    f.as_new();
    const std::string before = f.all();
    for (const char *name : {"g1", "g5", "n1", "r2"})
        EXPECT_TRUE(before.contains(name)) << name;
    using Cells = std::vector<std::pair<std::string, std::string>>;
    for (const auto &[what, cells] : {std::pair<const char *, Cells>{"a gate", {{"g1", ""}}}, {"a gate and its net", {{"g1", "n1"}}}, {"one with an exception", {{"g5", "n5"}}},
                                      {"those with settings", {{"g2", "n2"}, {"g3", "n3"}, {"g5", ""}, {"g6", "n6"}}}, {"a register", {{"r2", "q2"}}}, {"a clock buffer", {{"c1", ""}}},
                                      {"an output's buffer", {{"o0", ""}}}})
    {
        SCOPED_TRACE(what);
        f.take_out(cells);
        f.as_new();
        EXPECT_NE(f.all(), before);
        f.undo();
        f.as_new();
        EXPECT_EQ(f.all(), before);
    }
}

// The C++ API: their numbers stay, and stand for pins without timing.
TEST(DeletedCells, PinsOfTheApi)
{
    Gone f;
    sta::Timing timing = sta::Timing::of(f.session.handle());
    const auto old = timing.update();
    ASSERT_TRUE(old);
    f.take_out({{"g1", "n1"}});
    const auto now = timing.update();
    ASSERT_TRUE(now);
    EXPECT_FALSE(now->same_pins(*old));
    EXPECT_FALSE(now->pin("g1/A"));
    std::size_t without = 0;
    for (std::uint32_t i = 0; i < now->pin_count(); ++i)
        if (const sta::Pin pin{i}; !now->pin_id(pin).id.valid() && !now->port_id(pin).valid())
        {
            ++without;
            EXPECT_FALSE(now->slack(pin, sta::Analysis::setup));
            EXPECT_TRUE(now->arrivals(pin, sta::Analysis::setup, f.scenario).empty());
            EXPECT_TRUE(now->delays_to(pin, sta::Analysis::setup, f.scenario).empty());
            EXPECT_FALSE(now->load(pin, sta::Analysis::setup, sta::Transition::rise, f.scenario));
            const le::ext::ReadView view = f.session.read();
            const auto estimate = timing.estimate_resize(*now, view, pin, "INV_X4", f.scenario);
            ASSERT_FALSE(estimate);
            EXPECT_EQ(estimate.error().id, "STA-API-008");
        }
    EXPECT_EQ(without, 2u);
    // Those held stay as they were.
    EXPECT_TRUE(old->pin("g1/A") && old->pin_id(*old->pin("g1/A")).id.valid());
}
