// Depth derates (STA-111, plan §5.9.2): how deep and wide the paths through each
// cell are, by hand and against a listing of every path; which table a cell gets
// and what it gives; slack by hand; what is refused; and everything kept
// results follow. The random edits of the incremental tests have them too.

#include "check_fixture.hpp"
#include "current_library.hpp"

#include "report/depth_derates.hpp"
#include "search/depth_derates.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{
    using namespace sta::test;
    using le::StaEarlyLate::EARLY, le::StaEarlyLate::LATE;
    using le::StaPathPart::CLOCK, le::StaPathPart::DATA;
    using le::StaRiseFall::FALL, le::StaRiseFall::RISE;

    constexpr PathUse clock_use = PathUse::clock, data_use = PathUse::data;
    constexpr double um = 1e-6;

    std::string ocv_library()
    {
        std::ifstream in(liberty_data_dir / "sta_tt_0p9v_ocv.lib");
        return {std::istreambuf_iterator<char>(in), {}};
    }

    struct Place
    {
        std::string cell;
        double x, y; // microns
    };

    struct Deep : Checks
    {
        // With another library of the same cells too, the scenario's corner uses the usual one: it can't have both.
        explicit Deep(const std::string &design, const std::string &text = {}, const std::vector<std::string> &libs = {}) : Checks(design, text, libs)
        {
            if (libs.empty())
                return;
            le::ext::WriteView view = session.write("libraries");
            EXPECT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(scenario)->corner, {.library_names = std::vector<std::string>{"sta_tt_0p9v"}}));
        }
        le::LayoutId layout;

        void redo() { ASSERT_TRUE(session.write().redo()); }
        void on() { option("aocv_enabled", "true"); }
        le::StaCornerId corner() { return session.read().root().get_sta_scenario(scenario)->corner; }
        // A table for one corner, late unless it says otherwise.
        le::StaDepthDerateId table(le::StaDepthDerateData data)
        {
            data.corner = corner();
            if (data.early_late == le::StaEarlyLate::BOTH)
                data.early_late = LATE;
            le::ext::WriteView view = session.write("table");
            const auto made = view.create_sta_depth_derate(data);
            EXPECT_TRUE(made) << (made ? "" : made.error());
            return made ? *made : le::StaDepthDerateId{};
        }
        void place(const std::vector<Place> &places)
        {
            le::ext::WriteView view = session.write("place");
            if (!layout.valid())
                layout = view.create_layout({.design = top}).value();
            for (const Place &p : places)
                ASSERT_TRUE(view.create_placement({.layout = layout,
                                                   .name = p.cell,
                                                   .reference_design = view.root().get_instance(view.root().get_instance_by_name(schematic, p.cell))->reference_design,
                                                   .physical_only = false,
                                                   .placement_status = le::PlacementStatus::PLACED,
                                                   .location = at(p.x, p.y)}));
        }
        static le::Point at(double x, double y) { return {static_cast<int>(std::lround(1000 * x)), static_cast<int>(std::lround(1000 * y))}; }
        le::PlacementId placement(const std::string &cell)
        {
            const le::ext::ReadView view = session.read();
            for (const le::PlacementId id : view.root().get_layout_placements(layout))
                if (view.root().get_placement(id)->name == cell)
                    return id;
            ADD_FAILURE() << cell;
            return {};
        }
        // Times the scenario at a corner of the library with ocv_derate groups.
        void ocv()
        {
            le::ext::WriteView view = session.write("ocv");
            auto data = sta::model::default_corner("ocv");
            data.library_names = {"sta_tt_0p9v_ocv"};
            const auto corner = view.create_sta_corner(data);
            ASSERT_TRUE(corner);
            ASSERT_TRUE(view.update_sta_scenario(scenario, {.corner = *corner}));
        }

        Extent extent(const char *cell, PathUse use = data_use) { return arrivals()->derates().extent(netlist->find_instance(cell), use); }
        double depth(const char *cell, PathUse use = data_use) { return extent(cell, use).depth; }
        double distance(const char *cell, PathUse use = data_use) { return extent(cell, use).distance / um; }
        double factor(const char *from, const char *to, int mm = late, int rf = rise, PathUse use = data_use)
        {
            const auto a = arrivals();
            const auto &graph = a->network().graph();
            const VertexId x = graph.vertex(netlist->find_pin(from), graph.netlist().pins()[netlist->find_pin(from)].drives()), y = vertex_of(graph, to);
            for (const EdgeId e : graph.out_edges(x))
                if (graph.edges()[e].to == y)
                    return a->derates().factor(e, mm, rf, use);
            ADD_FAILURE() << from << " " << to;
            return 0;
        }
        VertexId vertex_of(const sta::graph::TimingGraph &graph, const char *pin) const
        {
            const Index p = netlist->find_pin(pin);
            return graph.vertex(p, netlist->pins()[p].drives());
        }
        TimingPath path(const char *to, int mm = late)
        {
            const Slacks &s = slacks();
            const auto found = find_paths(s, {.to = set({to}), .setup = mm == late, .hold = mm == early});
            EXPECT_EQ(found.size(), 1u) << to;
            return found.empty() ? TimingPath{} : found.front();
        }
        std::string refused()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->slacks(view, scenario);
            return result ? "" : result.error().id + " " + result.error().text;
        }
        std::string message(std::string_view id)
        {
            std::string out;
            for (const std::string &line : engine->messages().take_output())
                if (line.contains(id))
                    out = line;
            return out;
        }
        // Every path's slack, the endpoints' slacks and each cell's depth and distance.
        std::vector<double> see()
        {
            constexpr std::size_t every = 1000000;
            std::vector<double> out;
            for (const TimingPath &p : find_paths(slacks(), {.max_paths = every, .nworst = every}))
                out.push_back(p.slack());
            for (const EndpointSlack &e : timed->endpoints())
                out.push_back(e.slack);
            const Derates &derates = timed->arrivals().clocks().derates();
            if (derates.by_extents())
                for (Index i = 0; i < timed->arrivals().graph().netlist().instances().size(); ++i)
                    for (const PathUse use : {clock_use, data_use})
                        out.insert(out.end(), {derates.extent(i, use).depth, derates.extent(i, use).distance});
            return out;
        }
    };

    // From r1 to r2 through u1 and u2 or around them; a clock buffer both share, and one of r2's own.
    const char *const deep = R"(
module deep (clk, d, q, z);
  input clk, d;
  output q, z;
  wire k, k2, a, b, c, e, f;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(k2));
  DFF_X1 r1 (.D(d), .CK(k), .Q(a));
  INV_X1 u1 (.A(a), .Z(b));
  INV_X1 u2 (.A(b), .Z(c));
  NAND2_X1 x (.A(a), .B(c), .Z(e));
  DFF_X1 r2 (.D(e), .CK(k2), .Q(f));
  INV_X1 y (.A(f), .Z(q));
  AOI21_X1 w (.A1(d), .A2(d), .B(f), .Z(z));
endmodule
)";
    const char *const clk2 = "create_clock -name clk -period 2 [get_ports clk]";
    const char *const propagated = "set_propagated_clock clk";
    const std::vector<Place> places{{"r1", 0, 0}, {"u1", 30, 40}, {"u2", 5, 5}, {"x", 10, 0}, {"r2", 20, 0}, {"y", 20, 5}, {"c0", 0, 12}, {"c1", 21, 0}, {"w", 20, 0}};
}

TEST(DepthDerates, TableValues)
{
    DepthTable t{.depths = {1, 2, 4}, .distances = {0, 100 * um}, .values = {1.5, 1.7, 1.3, 1.4, 1.1, 1.2}};
    const auto at = [&](double depth, double distance) { return t.at({depth, distance * um}); };
    EXPECT_DOUBLE_EQ(at(1, 0), 1.5);
    EXPECT_DOUBLE_EQ(at(2, 100), 1.4);
    EXPECT_DOUBLE_EQ(at(1, 50), 1.6);
    EXPECT_DOUBLE_EQ(at(3, 0), 1.2);
    EXPECT_DOUBLE_EQ(at(1.5, 50), 1.475);
    // The nearest point's beyond the ends.
    EXPECT_DOUBLE_EQ(at(0.5, 0), 1.5);
    EXPECT_DOUBLE_EQ(at(9, 1000), 1.2);
    EXPECT_DOUBLE_EQ(at(9, 50), 1.15);
    // By only one of them.
    t = {.depths = {1, 3}, .values = {1.2, 1.1}};
    EXPECT_DOUBLE_EQ(at(2, 1000), 1.15);
    t = {.distances = {0, 100 * um}, .values = {1.1, 1.2}};
    EXPECT_DOUBLE_EQ(at(7, 25), 1.125);
    t = {.depths = {2}, .values = {1.2}};
    EXPECT_DOUBLE_EQ(at(1, 0), 1.2);
    EXPECT_DOUBLE_EQ(at(5, 0), 1.2);
}

TEST(DepthDerates, ExtentsByHand)
{
    Deep f("deep", deep);
    f.sdc({clk2, propagated, "set_input_delay 0 -clock clk [get_ports d]", "set_output_delay 0 -clock clk [get_ports {q z}]"});
    f.on();
    f.option("aocv_default_distance", "7");
    f.table({.depths = {1, 2}, .values = {1.2, 1.1}});
    // The fewest cells of any path through each, the launching register among them.
    for (const auto &[cell, depth] : {std::pair{"r1", 2.0}, {"u1", 4.0}, {"u2", 4.0}, {"x", 2.0}, {"r2", 2.0}, {"y", 2.0}, {"w", 1.0}})
        EXPECT_EQ(f.depth(cell), depth) << cell;
    EXPECT_EQ(f.depth("c0", clock_use), 1); // to r1
    EXPECT_EQ(f.depth("c1", clock_use), 2);
    EXPECT_EQ(f.distance("u1"), 7); // nothing is placed
    EXPECT_EQ(f.reported("STA-VAR-011"), 0u);

    f.place(places);
    for (const char *cell : {"r1", "u1", "u2", "x"})
        EXPECT_NEAR(f.distance(cell), 50, 1e-9) << cell;
    EXPECT_NEAR(f.distance("y"), 5, 1e-9);  // r2 and y
    EXPECT_NEAR(f.distance("r2"), 5, 1e-9); // y and w
    EXPECT_NEAR(f.distance("w"), 0, 1e-9);
    EXPECT_NEAR(f.distance("c0", clock_use), std::hypot(21, 12), 1e-9);
    // Without one of the locations the rest count.
    {
        const le::PlacementId id = f.placement("u1");
        ASSERT_TRUE(f.session.write("lift").delete_placement(id));
    }
    EXPECT_NEAR(f.distance("u1"), std::hypot(20, 5), 1e-9);
    // No table asks for a distance yet.
    EXPECT_EQ(f.reported("STA-VAR-011"), 0u);
    f.table({.distances = {0, 10}, .values = {1.1, 1.2}});
    EXPECT_EQ(f.refused(), "");
    EXPECT_TRUE(f.message("STA-VAR-011").contains("1 cell(s) have no location (first u1)"));
}

// Liberty's ocv_arc_depth: an AOI21_X1 counts twice.
TEST(DepthDerates, ArcDepths)
{
    Deep f("deep", deep, {ocv_library()});
    f.sdc({clk2, propagated, "set_input_delay 0 -clock clk [get_ports d]", "set_output_delay 0 -clock clk [get_ports {q z}]"});
    f.on();
    f.ocv();
    EXPECT_EQ(f.depth("w"), 2);
    EXPECT_EQ(f.depth("y"), 2);
    EXPECT_EQ(f.depth("u1"), 4);
}

// The library's own tables, and the same values as the corner's.
TEST(DepthDerates, LibraryTables)
{
    Deep f("deep", deep, {ocv_library()});
    f.sdc({clk2, propagated});
    f.place(places);
    f.on();
    f.ocv();
    expect_near(f.factor("x/A", "x/Z", late), 1.0525);   // depth 2, half way to 100 um
    expect_near(f.factor("x/A", "x/Z", early), 0.958);
    const double far = std::hypot(21, 12) / 100;
    EXPECT_GT(far, 0);
    const std::vector<double> library = f.see();
    f.table({.part = DATA, .depths = {1, 2, 4, 8}, .distances = {0, 100, 1000}, .values = {1.1, 1.105, 1.15, 1.05, 1.055, 1.1, 1.025, 1.03, 1.075, 1.0125, 1.0175, 1.0625}});
    f.table({.early_late = EARLY, .part = DATA, .depths = {1, 2, 4, 8}, .distances = {0, 100, 1000}, .values = {0.92, 0.916, 0.88, 0.96, 0.956, 0.92, 0.98, 0.976, 0.94, 0.99, 0.986, 0.95}});
    f.table({.part = CLOCK, .depths = {1, 2, 4, 8}, .values = {1.05, 1.025, 1.0125, 1.00625}});
    f.table({.early_late = EARLY, .part = CLOCK, .depths = {1, 2, 4, 8}, .values = {0.96, 0.98, 0.99, 0.995}});
    const std::vector<double> own = f.see();
    ASSERT_EQ(own.size(), library.size());
    for (std::size_t i = 0; i < own.size(); ++i)
        EXPECT_NEAR(own[i], library[i], 1e-9 * std::abs(library[i]) + 1e-20) << i;
    EXPECT_EQ(f.reported("STA-VAR-009"), 0u);
}

// Which table counts, and what plain derates, guardbands and increments do to it.
TEST(DepthDerates, Precedence)
{
    Deep f("deep", deep);
    f.sdc({clk2, propagated, "set_timing_derate -late 1.3", "set_timing_derate -early 0.8"});
    f.on();
    const auto u = [&](int rf = rise, int mm = late, PathUse use = data_use) { return f.factor("u1/A", "u1/Z", mm, rf, use); };
    f.table({.cells = {"DFF_X1"}, .depths = {1}, .values = {1.02}});
    EXPECT_EQ(u(), 1.3); // no table: the plain one
    EXPECT_EQ(f.factor("r1/CK", "r1/Q"), 1.02);
    f.table({.depths = {4}, .values = {1.05}});
    EXPECT_EQ(u(), 1.05); // instead of the plain one, not on top of it
    EXPECT_EQ(u(rise, early), 0.8);
    EXPECT_EQ(f.factor("r1/CK", "r1/Q"), 1.02); // the one that names it, though earlier
    f.table({.depths = {4}, .values = {1.06}});
    EXPECT_EQ(u(), 1.06); // the last
    f.table({.cells = {"sta_tt_0p9v/INV_*"}, .rf = RISE, .part = DATA, .depths = {4}, .values = {1.07}});
    f.table({.depths = {4}, .values = {1.08}});
    EXPECT_EQ(u(), 1.07);
    EXPECT_EQ(u(fall), 1.08);
    EXPECT_EQ(u(rise, late, clock_use), 1.08);
    // The guardband multiplies, an increment is added after it; a plain setting is replaced.
    f.sdc({"set_timing_derate -late 1.5 [get_cells u1]"});
    EXPECT_EQ(u(), 1.07);
    f.sdc({"set_timing_derate -late -aocvm_guardband 1.1 [get_cells u1]"});
    expect_near(u(), 1.07 * 1.1);
    f.sdc({"set_timing_derate -late -increment 0.02 [get_cells u1]"});
    expect_near(u(), 1.07 * 1.1 + 0.02);
    expect_near(f.factor("u2/A", "u2/Z"), 1.07);
    // On the plain one too, where there is no table.
    f.sdc({"set_timing_derate -early -aocvm_guardband 0.9 [get_cells u1]"});
    expect_near(u(rise, early), 0.8 * 0.9);
    // Checks have no depth: the plain derate.
    f.sdc({"set_timing_derate -late -cell_check 1.4"});
    EXPECT_EQ(f.arrivals()->derates().check_factor(f.netlist->find_instance("r2"), late, rise), 1.4);
}

TEST(DepthDerates, Nets)
{
    Deep f("deep", deep);
    f.sdc({clk2, propagated, "set_timing_derate -late 1.2"});
    f.on();
    f.table({.kind = le::StaArcKind::NET, .depths = {1, 2, 4}, .values = {1.4, 1.3, 1.1}});
    EXPECT_EQ(f.factor("u1/Z", "u2/A"), 1.1);
    EXPECT_EQ(f.factor("r1/Q", "x/A"), 1.3);
    EXPECT_EQ(f.factor("x/Z", "r2/D"), 1.3);
    EXPECT_EQ(f.factor("c0/Z", "r1/CK", late, rise, clock_use), 1.4);
    EXPECT_EQ(f.factor("u1/A", "u1/Z"), 1.2); // cells have none
    f.sdc({"set_timing_derate -late -net_delay -aocvm_guardband 1.1"});
    expect_near(f.factor("u1/Z", "u2/A"), 1.21);
    EXPECT_EQ(f.factor("u1/A", "u1/Z"), 1.2);
}

// Setup and hold slack from the delays without derates.
TEST(DepthDerates, PathByHand)
{
    Deep f("deep", deep);
    f.sdc({clk2, propagated});
    f.option("shared_clock_credit", "false");
    const auto sums = [](const std::vector<PathPoint> &points, const std::function<double(std::size_t)> &factor)
    {
        double out = 0;
        std::size_t cell = 0;
        for (const PathPoint &p : points)
            if (p.edge != sta::graph::none && p.incr > 1e-15)
                out += p.incr * factor(cell++);
        return out;
    };
    const TimingPath plain[2] = {f.path("r2/D", early), f.path("r2/D", late)};
    f.on();
    f.table({.depths = {1, 2, 4}, .values = {1.5, 1.3, 1.1}});
    f.table({.early_late = EARLY, .depths = {1, 2, 4}, .values = {0.6, 0.7, 0.9}});
    const TimingPath setup = f.path("r2/D", late), hold = f.path("r2/D", early);
    ASSERT_EQ(setup.points.size(), plain[late].points.size());
    // Setup: c0 alone; then r1 (2 deep), u1 and u2 (4) and x (2). The capture early: c0 1 deep, c1 2.
    const std::vector<double> deepest{1.3, 1.1, 1.1, 1.3}, capture{0.6, 0.7}, late_capture{1.5, 1.3}, shortest{0.7, 0.7};
    const double moved = sums(plain[late].launch_clock, [](auto) { return 0.5; }) + sums(plain[late].points, [&](std::size_t i) { return deepest.at(i) - 1; });
    const double captured = sums(plain[late].capture_clock, [&](std::size_t i) { return 1 - capture.at(i); });
    expect_near(setup.slack(), plain[late].slack() - moved - captured);
    // Hold goes the short way.
    const double sooner = sums(plain[early].launch_clock, [](auto) { return 0.4; }) + sums(plain[early].points, [&](std::size_t i) { return 1 - shortest.at(i); });
    const double later = sums(plain[early].capture_clock, [&](std::size_t i) { return late_capture.at(i) - 1; });
    expect_near(hold.slack(), plain[early].slack() - sooner - later);
    // What the clocks share is given back in full: the same table for both.
    f.option("shared_clock_credit", "true");
    const TimingPath credited = f.path("r2/D", late);
    expect_near(credited.slack() - setup.slack(), plain[late].launch_clock[2].arrival * (1.5 - 0.6));
}

namespace
{
    // Two latches, a gate, a divided clock, a clock used as data and a loop back.
    const char *const mixed = R"(
module mixed (ck, en, a, y);
  input ck, en, a;
  output y;
  wire k, kn, g, dv, dn, q1, q2, q3, n1, n2, n3, n4, l1, l2, m;
  CKBUF_X1 c0 (.A(ck), .Z(k));
  INV_X1 c1 (.A(k), .Z(kn));
  NAND2_X1 gate (.A(k), .B(n3), .Z(g));
  DFF_X1 div (.D(dn), .CK(k), .Q(dv));
  INV_X1 divn (.A(dv), .Z(dn));
  DFF_X1 r1 (.D(a), .CK(k), .Q(q1));
  INV_X1 u1 (.A(q1), .Z(n1));
  LATCH_X1 la (.D(n1), .G(k), .Q(l1));
  XOR2_X1 u2 (.A(l1), .B(q1), .Z(n2));
  LATCH_X1 lb (.D(n2), .G(kn), .Q(l2));
  INV_X1 u3 (.A(l2), .Z(n3));
  DFF_X1 r2 (.D(n3), .CK(g), .Q(q2));
  MUX2_X1 u4 (.I0(q2), .I1(l2), .S(k), .Z(m));
  DFF_X1 r3 (.D(m), .CK(dv), .Q(q3));
  XOR2_X1 u5 (.A(q3), .B(en), .Z(n4));
  BUF_X1 u6 (.A(n4), .Z(y));
endmodule
)";

    // Nothing on any path has a depth above the path's, or a distance below it: no path asks for more than its cells were given.
    void no_path_is_worse(Deep &f, std::size_t at_least)
    {
        (void)f.slacks();
        const auto &clocks = f.timed->arrivals().clocks();
        const auto &network = clocks.network();
        const auto &graph = network.graph();
        const Derates &derates = clocks.derates();
        const le::ext::ReadView view = f.session.read();
        const auto &instances = graph.netlist().instances();
        std::size_t looked = 0;
        // The edges of one path, and the pin it starts at.
        const auto look = [&](VertexId start, const std::vector<EdgeId> &edges, PathUse use)
        {
            double depth = 0, x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
            const auto add = [&](VertexId v)
            {
                const Index i = graph.netlist().pins()[graph.vertices()[v].pin].instance;
                const le::PlacementData *p = i == sta::netlist::none ? nullptr : view.root().get_placement(instances[i].placement);
                if (!p)
                    return;
                x0 = std::min<double>(x0, p->location->x), x1 = std::max<double>(x1, p->location->x);
                y0 = std::min<double>(y0, p->location->y), y1 = std::max<double>(y1, p->location->y);
            };
            add(start);
            for (const EdgeId e : edges)
            {
                add(graph.edges()[e].to);
                depth += graph.edges()[e].kind == sta::graph::EdgeKind::cell;
            }
            const double distance = x1 < x0 ? 0 : std::hypot(x1 - x0, y1 - y0) * 1e-9;
            for (const EdgeId e : edges)
            {
                if (graph.edges()[e].kind != sta::graph::EdgeKind::cell)
                    continue;
                const Index i = graph.netlist().pins()[graph.vertices()[graph.edges()[e].to].pin].instance;
                const Extent extent = derates.extent(i, use);
                ASSERT_LE(extent.depth, depth + 1e-12) << instances[i].name << " " << f.name(graph.edges()[edges.back()].to);
                ASSERT_GE(extent.distance, distance * (1 - 1e-12)) << instances[i].name << " " << f.name(graph.edges()[edges.back()].to);
                ++looked;
            }
        };
        f.crpr = false;
        for (const Whole &w : f.all())
        {
            std::vector<EdgeId> edges;
            for (const Point &p : w.points)
                if (p.edge != sta::graph::none)
                    edges.push_back(p.edge);
            if (!edges.empty())
                look(w.points.front().v, edges, data_use);
        }
        for (int c = 0; c < static_cast<int>(network.clocks().size()); ++c)
            for (std::size_t point = 0; point < network.points(c).size(); ++point)
                if (network.points(c)[point].sink)
                    for (int mm : {early, late})
                        for (int edge : {0, 1})
                            for (int rf : {rise, fall})
                            {
                                const auto way = clocks.way(c, static_cast<int>(point), mm, edge, rf);
                                std::vector<EdgeId> edges;
                                for (const auto &s : way)
                                    if (s.edge != sta::graph::none)
                                        edges.push_back(s.edge);
                                if (!edges.empty())
                                    look(network.points(c)[static_cast<std::size_t>(way.front().point)].vertex, edges, clock_use);
                            }
        EXPECT_GT(looked, at_least);
    }

    void scatter(Deep &f, unsigned seed)
    {
        std::mt19937 random(seed);
        std::vector<Place> places;
        for (const auto &i : f.netlist->instances())
            places.push_back({std::string(i.name), static_cast<double>(random() % 1000), static_cast<double>(random() % 1000)});
        f.place(places);
    }
}

TEST(DepthDerates, NoPathIsWorse)
{
    {
        Deep f("web", web);
        constrain(f);
        f.on();
        f.table({.depths = {1, 2}, .values = {1.2, 1.1}});
        scatter(f, 1);
        no_path_is_worse(f, 100);
    }
    Deep f("mixed", mixed);
    f.sdc({"create_clock -name clk -period 1 [get_ports ck]", "create_generated_clock -name half -source [get_ports ck] -divide_by 2 [get_pins div/Q]", "set_propagated_clock [all_clocks]",
           "set_input_delay 0.1 -clock clk [get_ports {a en}]", "set_output_delay 0.1 -clock clk [get_ports y]"});
    f.on();
    f.table({.depths = {1, 2}, .values = {1.2, 1.1}});
    scatter(f, 2);
    no_path_is_worse(f, 40);
}

TEST(DepthDerates, Refused)
{
    Deep f("deep", deep);
    f.sdc({clk2, propagated});
    f.on();
    // No table for any cell.
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-007")) << f.refused();
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-007"));
    f.table({.cells = {"BUF_X9", "MUX2_X1"}, .depths = {1}, .values = {1.1}});
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-007"));
    EXPECT_TRUE(f.message("STA-VAR-010").contains("1 name(s) in the corner's depth derates match no library cell (first BUF_X9)"));
    f.table({.cells = {"INV_X1"}, .depths = {1}, .values = {1.1}});
    EXPECT_EQ(f.refused(), "");
    EXPECT_TRUE(f.message("STA-VAR-009").contains("6 of 9 cells have no depth derate table (first c0)"));
    // Said once, until something else is to say.
    const auto said = f.reported("STA-VAR-009");
    f.sdc({"set_load 0.01 [get_nets a]"});
    EXPECT_EQ(f.refused(), "");
    f.sdc({"set_timing_derate -late 1.1 [get_cells x]"});
    EXPECT_EQ(f.refused(), "");
    EXPECT_EQ(f.reported("STA-VAR-009"), said);
    // Both kinds of variation.
    f.option("statistical_timing", "true");
    f.vary(0.1);
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-008")) << f.refused();
    // Not asked for, statistical timing keeps out of the way.
    f.option("statistical_timing", "auto");
    EXPECT_EQ(f.refused(), "");
    EXPECT_EQ(f.path("r2/D").check.sigmas, 0);
    f.option("aocv_enabled", "false");
    EXPECT_EQ(f.path("r2/D").check.sigmas, 3);
    f.undo();
    f.undo();
    f.undo();
    f.undo();
    EXPECT_EQ(f.refused(), "");
    // A guardband where there is nothing for it.
    const auto refuses = [&](const char *command, const char *what)
    {
        f.sdc({command});
        EXPECT_TRUE(f.refused().starts_with("STA-SRC-019") && f.refused().contains(what)) << command << ": " << f.refused();
        f.undo();
        EXPECT_EQ(f.refused(), "") << command;
    };
    refuses("set_timing_derate -late -aocvm_guardband -cell_check 1.1", "-aocvm_guardband with -cell_check");
    refuses("set_timing_derate -late -aocvm_guardband -dynamic 1.1", "-aocvm_guardband with -dynamic");
    refuses("set_timing_derate -late -aocvm_guardband -increment 0.1", "-aocvm_guardband with -increment");
    refuses("set_timing_derate -late -increment -2 [get_cells u1]", "come to 0 or less, first u1");
    f.sdc({"set_timing_derate -late -aocvm_guardband 1.1"});
    EXPECT_EQ(f.refused(), "");
    f.option("aocv_enabled", "false");
    EXPECT_TRUE(f.refused().contains("aocv_enabled is off")) << f.refused();

    // Tables that make no sense.
    le::ext::WriteView view = f.session.write("bad");
    const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
    using Data = le::StaDepthDerateData;
    const std::pair<Data, const char *> bad[] = {
        {Data{.corner = corner, .depths = {1}, .values = {1.1}}, "EARLY or LATE"},
        {Data{.corner = corner, .early_late = LATE, .values = {1.1}}, "needs -depths"},
        {Data{.corner = corner, .early_late = LATE, .depths = {1, 2}, .values = {1.1}}, "needs 2 values"},
        {Data{.corner = corner, .early_late = LATE, .depths = {1, 2}, .distances = {0, 5}, .values = {1.1, 1.1}}, "needs 4 values"},
        {Data{.corner = corner, .early_late = LATE, .depths = {2, 1}, .values = {1.1, 1.1}}, "-depths"},
        {Data{.corner = corner, .early_late = LATE, .depths = {1, 1}, .values = {1.1, 1.1}}, "-depths"},
        {Data{.corner = corner, .early_late = LATE, .distances = {-1, 1}, .values = {1.1, 1.1}}, "-distances"},
        {Data{.corner = corner, .early_late = LATE, .distances = {std::nan("")}, .values = {1.1}}, "-distances"},
        {Data{.corner = corner, .early_late = LATE, .depths = {1}, .values = {0}}, "more than 0"},
        {Data{.corner = corner, .cells = {""}, .early_late = LATE, .depths = {1}, .values = {1.1}}, "empty name"},
        {Data{.corner = corner, .cells = {"INV_X1"}, .kind = le::StaArcKind::NET, .early_late = LATE, .depths = {1}, .values = {1.1}}, "can't name library cells"},
    };
    for (const auto &[data, what] : bad)
    {
        const auto made = view.create_sta_depth_derate(data);
        ASSERT_FALSE(made) << what;
        EXPECT_TRUE(made.error().contains("STA-SCN-015") && made.error().contains(what)) << made.error();
    }
    const auto good = view.create_sta_depth_derate({.corner = corner, .early_late = LATE, .depths = {1, 2}, .values = {1.2, 1.1}});
    ASSERT_TRUE(good);
    EXPECT_FALSE(view.update_sta_depth_derate(*good, {.values = std::vector<double>{1.2}}));
    EXPECT_TRUE(view.update_sta_depth_derate(*good, {.depths = std::vector<double>{3}, .values = std::vector<double>{1.2}}));
}

// Read, change one thing the kept factors depend on, read again; then undo it,
// redo it and undo it. Each time the same as a new engine has.
TEST(DepthDerates, FollowsEachDependency)
{
    Deep f("deep", deep, {ocv_library()});
    f.sdc({clk2, propagated, "set_input_delay 0.1 -clock clk [get_ports d]", "set_output_delay 0.1 -clock clk [get_ports {q z}]"});
    f.place(places);
    f.option("aocv_default_distance", "40");
    f.on();
    const auto every = f.table({.depths = {1, 2, 4}, .distances = {0, 30, 100}, .values = {1.5, 1.6, 1.8, 1.3, 1.35, 1.5, 1.1, 1.15, 1.3}});
    const auto named = f.table({.cells = {"INV_X1"}, .depths = {1, 4}, .values = {1.4, 1.2}});
    f.table({.early_late = EARLY, .depths = {1, 4}, .distances = {0, 100}, .values = {0.6, 0.5, 0.9, 0.7}});
    const std::vector<double> base = f.see();
    const auto fresh = [&]
    {
        const std::vector<double> kept = f.see();
        const auto engine = std::exchange(f.engine, std::make_shared<sta::Engine>(f.ctx.other("liberty").value()));
        const std::vector<double> anew = f.see();
        f.engine = engine;
        EXPECT_TRUE(kept == anew);
        return kept;
    };
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = fresh();
        EXPECT_FALSE(changed == base);
        f.undo();
        EXPECT_TRUE(f.see() == base);
        f.redo();
        EXPECT_TRUE(f.see() == changed);
        f.undo();
        EXPECT_TRUE(f.see() == base);
    };
    const auto edit = [&](const std::function<void(le::ext::WriteView &)> &body)
    {
        return [&f, body]
        {
            le::ext::WriteView view = f.session.write("edit");
            body(view);
        };
    };
    const auto update = [&](le::StaDepthDerateId id, le::StaDepthDerateChanges changes)
    { return edit([id, changes](le::ext::WriteView &view) { ASSERT_TRUE(view.update_sta_depth_derate(id, changes)); }); };
    follows("aocv_enabled", [&] { f.option("aocv_enabled", "false"); });
    follows("a new table", [&] { f.table({.cells = {"DFF_X1"}, .depths = {1}, .values = {1.9}}); });
    follows("a deleted one", edit([&](auto &view) { ASSERT_TRUE(view.delete_sta_depth_derate(named)); }));
    follows("its cells", update(named, {.cells = std::vector<std::string>{"CKBUF_X1"}}));
    follows("cells or nets", update(every, {.kind = le::StaArcKind::NET}));
    follows("early or late", update(named, {.early_late = EARLY}));
    follows("rise or fall", update(named, {.rf = RISE}));
    follows("clock or data", update(every, {.part = CLOCK}));
    follows("its depths", update(every, {.depths = std::vector<double>{1, 3, 5}}));
    follows("its distances", update(every, {.distances = std::vector<double>{0, 40, 100}}));
    follows("its values", update(named, {.values = std::vector<double>{1.4, 1.25}}));
    follows("a location", edit([&, id = f.placement("u1")](auto &view) { ASSERT_TRUE(view.update_placement(id, {.location = Deep::at(60, 40)})); }));
    follows("a deleted location", edit([&, id = f.placement("u1")](auto &view) { ASSERT_TRUE(view.delete_placement(id)); }));
    follows("every location", edit([&](auto &view) { ASSERT_TRUE(view.delete_layout(f.layout)); }));
    follows("the corner", [&] { f.ocv(); });
    follows("a cell", [&] { f.swap("u1", "INV_X2"); });
    follows("a connection", edit([&](auto &view) { f.connect(view, "x", "A", "b"); }));
    follows("a connection in the clock", edit([&](auto &view) { f.connect(view, "r2", "CK", "k"); }));
    follows("a plain derate", [&] { f.sdc({"set_timing_derate -late -cell_check 1.1"}); });
    follows("a guardband", [&] { f.sdc({"set_timing_derate -late -aocvm_guardband 1.1 [get_cells u2]"}); });
    follows("an increment", [&] { f.sdc({"set_timing_derate -late -increment 0.1 [get_cells u2]"}); });
    follows("a disabled arc", [&] { f.sdc({"set_disable_timing -from A -to Z [get_cells x]"}); });
    follows("a case value", [&] { f.sdc({"set_case_analysis 1 [get_pins x/B]"}); });
    follows("another clock", [&] { f.sdc({"create_clock -name other -period 3 [get_pins u1/Z]"}); });
    follows("a delay", [&] { f.sdc({"set_load 0.05 [get_nets b]"}); });
    // The way to y ends in both, but z is no longer an end of paths, nor d a start.
    const auto id = [&](bool output)
    {
        const le::ext::ReadView view = f.session.read();
        for (const le::StaIoDelayId d : view.root().get_sta_mode_io_delays(f.mode))
            if (view.root().get_sta_io_delay(d)->output == output)
                return d;
        return le::StaIoDelayId{};
    };
    follows("an input delay", edit([&, d = id(false)](auto &view) { ASSERT_TRUE(view.delete_sta_io_delay(d)); }));
    follows("an output delay", edit([&, d = id(true)](auto &view) { ASSERT_TRUE(view.delete_sta_io_delay(d)); }));
    // Without a location the default distance counts.
    {
        le::ext::WriteView view = f.session.write("lift");
        ASSERT_TRUE(view.delete_layout(f.layout));
    }
    const std::vector<double> lifted = f.see();
    f.option("aocv_default_distance", "80");
    EXPECT_FALSE(fresh() == lifted);
    f.undo();
    EXPECT_TRUE(f.see() == lifted);
    f.undo();
    EXPECT_TRUE(f.see() == base);
    // How long a database unit is.
    {
        le::ext::WriteView view = f.session.write("units");
        const auto made = view.create_technology({.database_units_microns = 2000});
        ASSERT_TRUE(made) << made.error();
    }
    EXPECT_NEAR(f.distance("u1"), 25, 1e-9);
    EXPECT_FALSE(fresh() == base);

    // Off, neither tables nor locations are inputs: nothing is worked out again.
    f.option("aocv_enabled", "false");
    f.slacks();
    f.table({.depths = {1}, .values = {2}});
    const le::PlacementId moved = f.placement("u2");
    ASSERT_TRUE(f.session.write("move").update_placement(moved, {.location = Deep::at(1, 1)}));
    f.slacks();
    const auto worked = f.engine->worked(f.scenario);
    EXPECT_FALSE(worked.delays_full || worked.clocks_full || worked.arrivals_full || worked.slacks_full);
    EXPECT_EQ(worked.delays + worked.arrivals + worked.required, 0u);
}

// A resize looks at the resized cell alone, unless more may differ; a new engine finds the same.
TEST(DepthDerates, ResizesLittle)
{
    const auto resized = [](Deep &f, const char *what, bool full)
    {
        SCOPED_TRACE(what);
        const std::vector<double> before = f.see();
        for (const bool back : {false, true})
        {
            if (back)
                f.undo();
            else
                f.swap("u1", "INV_X2");
            const std::vector<double> kept = f.see();
            const auto worked = f.engine->worked(f.scenario);
            EXPECT_EQ(worked.derates_full, full);
            EXPECT_FALSE(worked.delays_full);
            if (!full)
            {
                EXPECT_FALSE(worked.clocks_full || worked.arrivals_full || worked.slacks_full);
            }
            const auto source = f.arrivals()->derates().source(f.netlist->find_instance("u1"), late, rise, data_use);
            const auto engine = std::exchange(f.engine, std::make_shared<sta::Engine>(f.ctx.other("liberty").value()));
            EXPECT_TRUE(f.see() == kept);
            EXPECT_EQ(f.arrivals()->derates().source(f.netlist->find_instance("u1"), late, rise, data_use), source);
            f.engine = engine;
            EXPECT_EQ(kept == before, back);
        }
    };
    const auto timed = [](Deep &f)
    {
        f.sdc({clk2, propagated});
        f.on();
        f.option("inc_full_threshold", "1");
    };
    {
        Deep f("deep", deep);
        timed(f);
        f.place(places);
        f.table({.depths = {1, 4}, .distances = {0, 100}, .values = {1.5, 1.7, 1.1, 1.3}});
        resized(f, "one table for all", false);
        f.table({.cells = {"INV_X2"}, .depths = {1, 4}, .values = {1.9, 1.6}});
        resized(f, "a table of its own", false);
        f.table({.cells = {"INV_X1"}, .rf = RISE, .depths = {1}, .values = {1.7}});
        f.sdc({"set_timing_derate -late -aocvm_guardband 1.05 [get_cells u1]", "set_timing_derate -late -increment 0.02 [get_cells u1]"});
        resized(f, "guardbands and increments of the cell", false);
        // No cell is of it yet, so it changes no derate until one is.
        f.sdc({"set_timing_derate -late -increment 0.1 [get_lib_cells INV_X2]"});
        resized(f, "a derate on a library cell", true);
    }
    {
        Deep f("deep", deep);
        timed(f);
        f.table({.cells = {"INV_X1", "DFF_X1"}, .depths = {1}, .values = {1.5}});
        resized(f, "without a table", true);
        // As many cells have no table as a new engine says.
        f.swap("u1", "INV_X2");
        f.see();
        EXPECT_GT(f.reported("STA-VAR-009"), 0u);
    }
    {
        Deep f("deep", deep);
        timed(f);
        f.table({.depths = {1}, .values = {1.5}});
        f.table({.cells = {"INV_X2"}, .distances = {0, 100}, .values = {1.5, 1.6}});
        f.option("aocv_default_distance", "50");
        EXPECT_EQ(f.reported("STA-VAR-011"), 0u);
        resized(f, "a distance, and cells without a location", true);
        EXPECT_EQ(f.reported("STA-VAR-011"), 1u); // not again after the undo
    }
    {
        std::string library = sta::test::standard_library();
        const std::string cell = "  cell (INV_X2) {\n";
        ASSERT_NE(library.find(cell), std::string::npos);
        library.insert(library.find(cell) + cell.size(), "    ocv_arc_depth : 2;\n");
        Deep f("deep", deep, {library});
        timed(f);
        f.table({.depths = {1, 2, 6}, .values = {1.5, 1.4, 1.1}});
        resized(f, "another depth", true);
    }
    {
        Deep f("deep", deep);
        timed(f);
        f.table({.depths = {1}, .values = {1.5}});
        f.table({.cells = {"INV_X2"}, .depths = {1}, .values = {0.2}});
        f.sdc({"set_timing_derate -late -increment -0.5 [get_cells u1]"});
        EXPECT_EQ(f.refused(), "");
        f.swap("u1", "INV_X2");
        const std::string text = f.refused();
        EXPECT_TRUE(text.contains("come to 0 or less, first u1")) << text;
        f.undo();
        EXPECT_EQ(f.refused(), "");
    }
}

// A resize along with a change of each other thing the derates kept over one depend on.
TEST(DepthDerates, ResizesWithOtherChanges)
{
    Deep f("deep", deep);
    f.sdc({clk2, propagated});
    f.option("inc_full_threshold", "1");
    f.on();
    f.place(places);
    f.option("aocv_default_distance", "12");
    const le::StaDepthDerateId table = f.table({.depths = {1, 4}, .distances = {0, 100}, .values = {1.5, 1.7, 1.1, 1.3}});
    f.table({.cells = {"INV_X2"}, .depths = {1, 4}, .distances = {0, 100}, .values = {1.9, 2.0, 1.6, 1.7}});
    const std::vector<double> before = f.see();
    f.swap("u1", "INV_X2");
    const std::vector<double> resized = f.see();
    EXPECT_FALSE(resized == before);
    f.undo();
    const auto along = [&](const char *what, const std::function<void()> &change, int undos = 1)
    {
        SCOPED_TRACE(what);
        EXPECT_TRUE(f.see() == before);
        f.swap("u1", "INV_X2");
        change();
        const std::vector<double> kept = f.see();
        EXPECT_FALSE(kept == resized);
        const auto engine = std::exchange(f.engine, std::make_shared<sta::Engine>(f.ctx.other("liberty").value()));
        EXPECT_TRUE(f.see() == kept);
        f.engine = engine;
        for (int i = 0; i <= undos; ++i)
            f.undo();
        EXPECT_TRUE(f.see() == before);
    };
    const auto edit = [&](const std::function<void(le::ext::WriteView &)> &body)
    {
        return [&f, body]
        {
            le::ext::WriteView view = f.session.write("edit");
            body(view);
        };
    };
    along("a table", edit([&](auto &view) { ASSERT_TRUE(view.update_sta_depth_derate(table, {.values = std::vector<double>{1.4, 1.7, 1.1, 1.3}})); }));
    along("a plain derate", [&] { f.sdc({"set_timing_derate -late -increment 0.05 [get_cells u2]"}); });
    const le::PlacementId u1 = f.placement("u1");
    along("a location", edit([&](auto &view) { ASSERT_TRUE(view.update_placement(u1, {.location = Deep::at(300, 300)})); }));
    const auto lift = [&]
    {
        {
            le::ext::WriteView view = f.session.write("lift");
            for (const le::PlacementId id : std::vector(view.root().get_layout_placements(f.layout).begin(), view.root().get_layout_placements(f.layout).end()))
                ASSERT_TRUE(view.delete_placement(id));
        }
        f.option("aocv_default_distance", "80");
    };
    along("no locations, and the option for them", lift, 2);
    along("the paths there are", [&] { f.sdc({"set_case_analysis 0 [get_pins x/A]"}); });
    along("depth derates off", [&] { f.option("aocv_enabled", "false"); });
}

// Moving one cell times the paths through it again, not the design.
TEST(DepthDerates, MovesLittle)
{
    std::string body;
    for (int i = 0; i < 200; ++i)
        body += std::format("  wire a{0}, b{0};\n  DFF_X1 s{0} (.D(d), .CK(clk), .Q(a{0}));\n  INV_X1 u{0} (.A(a{0}), .Z(b{0}));\n  DFF_X1 e{0} (.D(b{0}), .CK(clk), .Q());\n", i);
    Deep f("wide", "module wide (clk, d);\n  input clk, d;\n" + body + "endmodule\n");
    f.sdc({clk2});
    f.on();
    f.table({.distances = {0, 1000}, .values = {1, 2}});
    scatter(f, 3);
    f.slacks();
    const double before = f.slack("e7/D", CheckKind::setup);
    const le::PlacementId id = f.placement("u7");
    {
        le::ext::WriteView view = f.session.write("move");
        ASSERT_TRUE(view.update_placement(id, {.location = Deep::at(5000, 5000)}));
    }
    EXPECT_LT(f.slack("e7/D", CheckKind::setup), before);
    const auto worked = f.engine->worked(f.scenario);
    EXPECT_FALSE(worked.delays_full || worked.clocks_full || worked.arrivals_full || worked.slacks_full);
    EXPECT_LT(worked.arrivals, 10u);
}

TEST(DepthDerates, Report)
{
    Deep f("deep", deep, {ocv_library()});
    f.sdc({clk2, propagated, "set_timing_derate -late 1.25 [get_cells x]"});
    const auto report = [&](const std::vector<std::string> &args)
    {
        le::ext::ReadView view = f.session.read();
        const auto result = sta::report::depth_derates(*f.engine, view, args, "2026-01-02 03:04:05");
        return result ? *result : result.error().id;
    };
    EXPECT_EQ(report({}), "STA-RPT-010");
    f.place(places);
    f.on();
    EXPECT_EQ(report({}), "STA-VAR-007");
    f.table({.cells = {"INV_X1"}, .rf = RISE, .depths = {4}, .values = {1.3}});
    f.table({.cells = {"CKBUF_X1"}, .early_late = EARLY, .depths = {1, 2}, .values = {0.6, 0.7}});
    const std::string text = report({"-digits", "2"});
    // Furthest apart first.
    const std::vector<std::string> lines{"1.0     24.2      0.60        0.60        1.00       1.00       clock  corner, plain  c0\n",
                                         "2.0     24.2      0.70        0.70        1.00       1.00       clock  corner, plain  c1\n",
                                         "4.0     50.0      1.00        1.00        1.30       1.00       data   corner, plain  u1\n",
                                         "2.0     50.0      1.00        1.00        1.25       1.25       data   plain          x\n"};
    std::size_t at = 0;
    for (const std::string &line : lines)
    {
        const std::size_t next = text.find(line, at);
        EXPECT_NE(next, std::string::npos) << line << "\n" << text;
        at = next == std::string::npos ? at : next;
    }
    const std::string some = report({"-cells", "u* nothing", "-count", "1"});
    EXPECT_TRUE(some.contains("u1") && !some.contains("c0") && some.contains("1 more; -count shows more of them")) << some;
    EXPECT_TRUE(report({"-cells", "nothing"}).contains("no path goes through such a cell"));
    EXPECT_EQ(report({"-cells", ""}), "STA-RPT-001");
    EXPECT_EQ(report({"-count", "0"}), "STA-RPT-001");
    f.ocv();
    EXPECT_TRUE(report({}).contains("library")) << report({});
}

// Saved and reopened: the same slacks.
TEST(DepthDerates, Saved)
{
    Deep f("deep", deep);
    f.sdc({clk2, propagated});
    f.place(places);
    f.on();
    f.option("aocv_default_distance", "12");
    f.table({.cells = {"INV_*", "DFF_X1"}, .rf = FALL, .part = DATA, .depths = {1, 2.5, 4}, .distances = {0, 80}, .values = {1.5, 1.6, 1.3, 1.35, 1.1, 1.15}});
    f.table({.early_late = EARLY, .depths = {1, 4}, .values = {0.6, 0.9}});
    f.table({.kind = le::StaArcKind::NET, .distances = {0, 80}, .values = {1.5, 1.6}});
    std::vector<double> expected;
    for (const EndpointSlack &e : f.slacks().endpoints())
        expected.push_back(e.slack);
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_depth_derates_{}.led", getpid());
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
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_deep"), "deep"))));
        scenario = (*sta::model::ensure_scenarios(view)).front();
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    le::ext::ReadView view = reopened.read();
    const auto after = sta::engine(ctx)->slacks(view, scenario);
    ASSERT_TRUE(after) << after.error().text;
    std::vector<double> found;
    for (const EndpointSlack &e : (*after)->endpoints())
        found.push_back(e.slack);
    EXPECT_TRUE(found == expected);
}

// Statistical timing with the library's own tables by distance (ocv_derate_distance_group, plan
// §5.9.3): late 1, 1.02 and 1.2, early 1, 0.99 and 0.9 at 0, 100 and 1000 um.
namespace
{
    struct Far : Deep
    {
        explicit Far(const std::vector<std::string> &more = {}, const char *text = deep) : Deep("deep", text, libraries(more))
        {
            sdc({clk2, propagated, "set_input_delay 0.1 -clock clk [get_ports d]", "set_output_delay 0.1 -clock clk [get_ports {q z}]"});
            ocv();
        }
        static std::vector<std::string> libraries(std::vector<std::string> more)
        {
            more.push_back(ocv_library());
            return more;
        }
        void far(const char *microns) { option("aocv_default_distance", microns); }
        double deviation(const char *cell, int mm = late, PathUse use = data_use) { return arrivals()->derates().distance_factor(netlist->find_instance(cell), mm, rise, use); }
    };

    double root(double x) { return std::sqrt(std::max(0.0, x)); }

    // Of a way's cells the sum of the delays and of the variances, and the nets' delays.
    struct Sum
    {
        double cells = 0, variance = 0, nets = 0;
    };
    Sum sum(Far &f, const std::vector<PathPoint> &points)
    {
        Sum out;
        const auto &graph = f.timed->arrivals().graph();
        for (const PathPoint &p : points)
            if (p.edge != sta::graph::none)
            {
                if (graph.edges()[p.edge].kind == sta::graph::EdgeKind::cell)
                    out.cells += p.incr, out.variance += p.incr_spread.variance;
                else
                    out.nets += p.incr;
            }
        return out;
    }
    // The same library without the tables, or with others.
    std::string edited(const std::string &from, const std::string &to)
    {
        std::string text = ocv_library();
        const std::size_t at = text.find(from);
        EXPECT_NE(at, std::string::npos) << from;
        return text.replace(at, from.size(), to);
    }
    const char *const by_distance = "  default_ocv_derate_distance_group : lvf_distance;\n";
}

// Delays and deviations by the factor, checks and nets not; the clocks' shared part cancels.
TEST(DistanceDerates, PathByHand)
{
    Far f;
    f.option("statistical_transitions", "false");
    for (const int mm : {early, late})
    {
        SCOPED_TRACE(mm);
        f.far("0");
        const TimingPath near = f.path("r2/D", mm);
        ASSERT_GT(near.check.sigmas, 0);
        const Sum launch = sum(f, near.launch_clock), data = sum(f, near.points), capture = sum(f, near.capture_clock);
        ASSERT_GT(data.variance, 0);
        f.far("1000");
        const TimingPath far = f.path("r2/D", mm);
        const double own = mm == late ? 1.2 : 0.9, other = mm == late ? 0.9 : 1.2, sign = mm == late ? -1 : 1;
        const Sum moved = sum(f, far.points);
        EXPECT_NEAR(moved.cells, data.cells * own, 1e-9 * data.cells);
        EXPECT_NEAR(moved.nets, data.nets, 1e-9 * data.cells);
        EXPECT_NEAR(moved.variance, data.variance * own * own, 1e-9 * data.variance);
        EXPECT_NEAR(far.check.arrival_spread.variance, (launch.variance + data.variance) * own * own, 1e-9 * data.variance);
        EXPECT_NEAR(far.check.clock_spread.variance, capture.variance * other * other, 1e-9 * data.variance);
        EXPECT_EQ(far.check.value_spread.variance, near.check.value_spread.variance);
        // Slack without the credit, from its parts.
        f.option("shared_clock_credit", "false");
        const double wide = f.path("r2/D", mm).slack();
        f.undo();
        f.undo();
        f.option("shared_clock_credit", "false");
        const double narrow = f.path("r2/D", mm).slack();
        f.undo();
        const double check = near.check.value_spread.variance;
        const double means = sign * ((launch.cells + data.cells) * (own - 1) - capture.cells * (other - 1));
        const double before = root(launch.variance + data.variance + capture.variance + check);
        const double after = root((launch.variance + data.variance) * own * own + capture.variance * other * other + check);
        EXPECT_NEAR(wide - narrow, means - 3 * (after - before), 1e-9 * near.points.back().arrival);
    }
}

// The factor itself: from the cells' places, on top of the plain derates, and only in statistical timing.
TEST(DistanceDerates, Factors)
{
    Far f;
    f.place(places);
    f.slacks();
    EXPECT_NEAR(f.distance("u1"), 50, 1e-9);
    expect_near(f.deviation("u1"), 1.01);
    expect_near(f.deviation("u1", early), 0.995);
    expect_near(f.deviation("c0", late, clock_use), 1 + 0.02 * std::hypot(21, 12) / 100);
    expect_near(f.factor("u1/A", "u1/Z"), 1.01);
    EXPECT_EQ(f.factor("u1/Z", "u2/A"), 1);
    f.sdc({"set_timing_derate -late 1.1", "set_timing_derate -late -increment 0.1 [get_cells u1]", "set_timing_derate -late -pocvm_guardband 1.5 [get_cells u1]"});
    expect_near(f.factor("u1/A", "u1/Z"), 1.2 * 1.5 * 1.01);
    expect_near(f.factor("u2/A", "u2/Z"), 1.1 * 1.01);
    expect_near(f.deviation("u1"), 1.01);
    EXPECT_EQ(f.reported("STA-VAR-011"), 0u);
    // The corner's own tables are for depth derates.
    f.table({.depths = {1}, .values = {3}});
    expect_near(f.factor("u2/A", "u2/Z"), 1.1 * 1.01);
    f.undo();
    f.undo(); // the guardband, which depth derates don't take
    f.option("aocv_enabled", "true");
    f.slacks();
    EXPECT_FALSE(f.arrivals()->derates().by_distance());
    f.undo();
    f.option("statistical_timing", "off");
    f.slacks();
    EXPECT_FALSE(f.arrivals()->derates().by_distance());
    EXPECT_EQ(f.factor("u2/A", "u2/Z"), 1.1);
    f.undo();
    {
        const le::PlacementId id = f.placement("u1");
        ASSERT_TRUE(f.session.write("lift").delete_placement(id));
    }
    EXPECT_NEAR(f.distance("u1"), std::hypot(20, 5), 1e-9);
    EXPECT_TRUE(f.message("STA-VAR-011").contains("1 cell(s) have no location (first u1): the libraries' derates by distance"));
}

// A path timed again on its own has its own distance: here the short way from r1 to r2 goes around u1, which is far out.
TEST(DistanceDerates, PathsOnTheirOwn)
{
    Far f;
    f.option("statistical_transitions", "false");
    std::vector<Place> wide = places;
    wide[1] = {"u1", 600, 800};
    f.place(wide);
    constexpr std::size_t every = 1000000;
    const auto all = [&](Recalc recalc) { return find_paths(f.slacks(), {.max_paths = every, .nworst = every, .recalc = recalc}); };
    const auto graph = all(Recalc::off), own = all(Recalc::listed);
    ASSERT_EQ(graph.size(), own.size());
    std::size_t gained[2] = {};
    for (const TimingPath &p : own)
    {
        const auto same = [&](const TimingPath &g)
        { return g.check.mm == p.check.mm && g.check.launch == p.check.launch && g.check.clock_edge == p.check.clock_edge && g.check.kind == p.check.kind && std::ranges::equal(g.points, p.points, [](const PathPoint &a, const PathPoint &b) { return a.vertex == b.vertex && a.rf == b.rf; }); };
        const auto g = std::ranges::find_if(graph, same);
        ASSERT_NE(g, graph.end());
        EXPECT_GE(p.slack(), g->slack() - 1e-18);
        bool around = f.name(p.points.back().vertex) == "r2/D";
        for (const PathPoint &x : p.points)
            around &= f.name(x.vertex) != "u1/A";
        if (!around)
            continue;
        // r1 (0, 0), x (10, 0) and r2 (20, 0).
        const int mm = p.check.mm;
        const double near = mm == late ? 1 + 0.02 * 0.2 : 1 - 0.01 * 0.2;
        for (std::size_t i = 1; i < p.points.size(); ++i)
            if (p.points[i].incr_spread.variance > 0)
            {
                const double ratio = near / f.deviation(f.name(p.points[i].vertex) == "x/Z" ? "x" : "r1", mm);
                EXPECT_NE(ratio, 1);
                expect_near(p.points[i].derate, near);
                // Its transition is its own too, and the better of two deviations counts.
                if (p.points[i].own.in_slew != p.points[i].own.in_slew || p.points[i].own.in_slew == 0)
                {
                    EXPECT_NEAR(p.points[i].incr_spread.variance, g->points[i].incr_spread.variance * ratio * ratio, 1e-9 * g->points[i].incr_spread.variance);
                }
            }
        EXPECT_GT(p.slack(), g->slack());
        ++gained[mm];
    }
    EXPECT_GT(gained[early], 0u);
    EXPECT_GT(gained[late], 0u);
}

// Read, change one thing alone, read again, and undo: always as a new engine has it.
TEST(DistanceDerates, FollowsEachDependency)
{
    std::string other = edited("values (\"1, 1.02, 1.2\");", "values (\"1, 1.05, 1.5\");"), bare = edited(by_distance, "");
    const std::string name = "library (sta_tt_0p9v_ocv)";
    ASSERT_NE(other.find(name), std::string::npos);
    other.replace(other.find(name), name.size(), "library (other)");
    bare.replace(bare.find(name), name.size(), "library (bare)");
    Far f({other, bare});
    f.place(places);
    f.far("40");
    const std::vector<double> base = f.see();
    const auto fresh = [&]
    {
        const std::vector<double> kept = f.see();
        const auto engine = std::exchange(f.engine, std::make_shared<sta::Engine>(f.ctx.other("liberty").value()));
        EXPECT_TRUE(f.see() == kept);
        f.engine = engine;
        return kept;
    };
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = fresh();
        EXPECT_FALSE(changed == base);
        f.undo();
        EXPECT_TRUE(f.see() == base);
        f.redo();
        EXPECT_TRUE(f.see() == changed);
        f.undo();
        EXPECT_TRUE(f.see() == base);
    };
    const auto edit = [&](const std::function<void(le::ext::WriteView &)> &body)
    {
        return [&f, body]
        {
            le::ext::WriteView view = f.session.write("edit");
            body(view);
        };
    };
    const auto libraries = [&](const char *library)
    { return edit([&f, library](auto &view) { ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{library}})); }); };
    follows("a library with another table", libraries("other"));
    follows("one with none", libraries("bare"));
    follows("a location", edit([&, id = f.placement("u1")](auto &view) { ASSERT_TRUE(view.update_placement(id, {.location = Deep::at(60, 40)})); }));
    follows("a deleted location", edit([&, id = f.placement("u1")](auto &view) { ASSERT_TRUE(view.delete_placement(id)); }));
    follows("every location", edit([&](auto &view) { ASSERT_TRUE(view.delete_layout(f.layout)); }));
    follows("a cell", [&] { f.swap("u1", "INV_X2"); });
    follows("a connection", edit([&](auto &view) { f.connect(view, "x", "A", "b"); }));
    follows("a connection in the clock", edit([&](auto &view) { f.connect(view, "r2", "CK", "k"); }));
    follows("a plain derate", [&] { f.sdc({"set_timing_derate -late 1.1 [get_cells u2]"}); });
    follows("a guardband", [&] { f.sdc({"set_timing_derate -late -pocvm_guardband 1.1 [get_cells u2]"}); });
    follows("a factor of the deviation", [&] { f.sdc({"set_timing_derate -late -pocvm_coefficient_scale_factor 1.1 [get_cells u2]"}); });
    follows("a disabled arc", [&] { f.sdc({"set_disable_timing -from A -to Z [get_cells x]"}); });
    follows("a case value", [&] { f.sdc({"set_case_analysis 1 [get_pins x/B]"}); });
    follows("aocv_enabled", [&] { f.option("aocv_enabled", "true"); });
    follows("statistical_timing", [&] { f.option("statistical_timing", "off"); });
    follows("statistical_sigmas", [&] { f.option("statistical_sigmas", "2"); });
    // Without a location the default distance counts.
    ASSERT_TRUE(f.session.write("lift").delete_layout(f.layout));
    const std::vector<double> lifted = f.see();
    f.far("80");
    EXPECT_FALSE(fresh() == lifted);
    f.undo();
    EXPECT_TRUE(f.see() == lifted);
    f.undo();
    EXPECT_TRUE(f.see() == base);
    {
        le::ext::WriteView view = f.session.write("units");
        ASSERT_TRUE(view.create_technology({.database_units_microns = 2000}));
    }
    EXPECT_FALSE(fresh() == base);
}

// A resize looks at the resized cell alone and a move at the paths through it.
TEST(DistanceDerates, EditsLittle)
{
    // Only INV_X2 has a table, or every cell.
    std::string one = edited(by_distance, "");
    const std::string cell = "  cell (INV_X2) {\n";
    ASSERT_NE(one.find(cell), std::string::npos);
    one.insert(one.find(cell) + cell.size(), "    ocv_derate_distance_group : lvf_distance;\n");
    for (const bool every : {true, false})
    {
        SCOPED_TRACE(every);
        Deep f("deep", deep, {every ? ocv_library() : one});
        f.sdc({clk2, propagated});
        f.option("inc_full_threshold", "1");
        f.place(places);
        f.ocv();
        const std::vector<double> before = f.see();
        for (const bool back : {false, true, false, true})
        {
            if (back)
                f.undo();
            else
                f.swap("u1", "INV_X2");
            const std::vector<double> kept = f.see();
            const auto worked = f.engine->worked(f.scenario);
            EXPECT_EQ(worked.derates_full, !every);
            EXPECT_FALSE(every && (worked.delays_full || worked.clocks_full || worked.arrivals_full || worked.slacks_full));
            EXPECT_EQ(f.arrivals()->derates().by_distance(), every || !back);
            const auto engine = std::exchange(f.engine, std::make_shared<sta::Engine>(f.ctx.other("liberty").value()));
            EXPECT_TRUE(f.see() == kept);
            f.engine = engine;
            EXPECT_EQ(kept == before, back);
        }
        // Two cells with a table, then one.
        f.swap("u1", "INV_X2");
        f.swap("u2", "INV_X2");
        f.see();
        f.swap("u2", "INV_X1");
        const std::vector<double> kept = f.see();
        EXPECT_FALSE(f.engine->worked(f.scenario).derates_full);
        f.engine = std::make_shared<sta::Engine>(f.ctx.other("liberty").value());
        EXPECT_TRUE(f.see() == kept);
    }
}

TEST(DistanceDerates, Refused)
{
    Deep f("deep", deep, {edited("values (\"1, 1.02, 1.2\");", "values (\"1, 1.02, -1.2\");")});
    f.sdc({clk2, propagated});
    f.ocv();
    EXPECT_EQ(f.refused(), "");
    f.option("aocv_default_distance", "1000");
    const std::string text = f.refused();
    EXPECT_TRUE(text.starts_with("STA-SRC-019") && text.contains("the libraries' derates by distance (those of 9 object(s) come to 0 or less, first c0)")) << text;
    f.undo();
    EXPECT_EQ(f.refused(), "");
}
