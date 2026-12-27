// Statistical timing (STA-112, plan §5.9.3): each arc's standard deviation from
// LVF tables or the corner's ratios; a path's slack by hand, with what its clocks
// share, derates, latches and pulses; the library's moments, by hand and against samples; endpoints whose worst mean isn't their worst
// slack; what is refused; and everything kept results follow. The path search is
// compared with a listing of every path in the paths, crpr and latches tests.

#include "check_fixture.hpp"
#include "moment_library.hpp"

#include "report/paths.hpp"
#include "report/pulses.hpp"
#include "search/pulses.hpp"
#include "si/windows.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace sta::test;
    using le::StaEarlyLate::EARLY, le::StaEarlyLate::LATE;
    using le::StaRiseFall::FALL, le::StaRiseFall::RISE;

    std::string ocv_library()
    {
        std::ifstream in(liberty_data_dir / "sta_tt_0p9v_ocv.lib");
        return {std::istreambuf_iterator<char>(in), {}};
    }

    struct Varied : Checks
    {
        // With the library that has LVF tables too, the scenario's corner uses the usual one: it can't have both.
        explicit Varied(const std::string &design, const std::string &text = {}, const std::vector<std::string> &libs = {}) : Checks(design, text, libs)
        {
            if (std::ranges::find(libs, ocv_library()) != libs.end())
                use({"sta_tt_0p9v"});
        }
        void use(std::vector<std::string> names)
        {
            le::ext::WriteView view = session.write("use");
            EXPECT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(scenario)->corner, {.library_names = std::move(names)}));
        }

        void undo(int times = 1)
        {
            for (int i = 0; i < times; ++i)
                ASSERT_TRUE(session.write().undo());
        }
        void redo() { ASSERT_TRUE(session.write().redo()); }
        void statistical() { option("statistical_timing", "true"); }
        // Times the scenario at a corner of the library with LVF tables.
        le::StaCornerId lvf()
        {
            le::ext::WriteView view = session.write("lvf");
            auto data = sta::model::default_corner("lvf");
            data.library_names = {"sta_tt_0p9v_ocv"};
            const auto corner = view.create_sta_corner(data);
            EXPECT_TRUE(corner);
            EXPECT_TRUE(view.update_sta_scenario(scenario, {.corner = *corner}));
            return *corner;
        }
        TimingPath path(const char *to, int mm = late, const char *from = nullptr)
        {
            const Slacks &s = slacks();
            PathQuery q{.to = set({to}), .setup = mm == late, .hold = mm == early};
            if (from)
                q.from = set({from});
            const auto found = find_paths(s, q);
            EXPECT_EQ(found.size(), 1u) << to;
            return found.empty() ? TimingPath{} : found.front();
        }
        double endpoint(const char *pin, int mm = late)
        {
            const Slacks &s = slacks();
            const VertexId v = s.arrivals().graph().vertex(netlist->find_pin(pin), false);
            double out = std::numeric_limits<double>::infinity();
            for (const EndpointSlack &e : s.endpoints())
                if (e.endpoint == v && e.mm == mm)
                    out = std::min(out, e.slack);
            return out;
        }
        // The arc's edge that ends a point of a path.
        double sigma(const PathPoint &p, const PathPoint &before, int mm) const
        {
            return timed->arrivals().clocks().delays_ptr()->sigma(p.edge, mm, before.rf, p.rf);
        }
        EdgeId edge(const char *from, const char *to)
        {
            const auto network = this->network();
            const auto &graph = network->graph();
            const VertexId x = graph.vertex(netlist->find_pin(from), false), y = graph.vertex(netlist->find_pin(to), true);
            for (const EdgeId e : graph.out_edges(x))
                if (graph.edges()[e].to == y)
                    return e;
            ADD_FAILURE() << from << " " << to;
            return 0;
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
        // Every path's slack and variance, and the endpoints' slacks.
        std::vector<double> see()
        {
            std::vector<double> out;
            for (const TimingPath &p : find_paths(slacks(), {.max_paths = every, .nworst = every}))
                out.insert(out.end(), {p.slack(), p.check.variance()});
            for (const EndpointSlack &e : timed->endpoints())
                out.push_back(e.slack);
            return out;
        }
        std::string report(const std::vector<std::string> &args)
        {
            le::ext::ReadView view = session.read();
            auto result = sta::report::report_paths(*engine, view, args, "2026-01-02 03:04:05");
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return result.value_or("");
        }
        static constexpr std::size_t every = 1000000;
    };

    double square(double x) { return x * x; }
    // (expect_near() allows for more than a whole variance.)
    void expect_moment(double actual, double expected) { EXPECT_NEAR(actual, expected, std::abs(expected) * 1e-9); }
    // The squares of a fraction of each step of a way.
    double squares(const std::vector<PathPoint> &points, double ratio)
    {
        double out = 0;
        for (const PathPoint &p : points)
            if (p.edge != sta::graph::none)
                out += square(ratio * p.incr);
        return out;
    }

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
}

// Every cell a tenth of its delay: the squares add up along both clocks and the
// data, less the shared buffer's in each.
TEST(Statistical, PathByHand)
{
    Varied f("tree", tree);
    f.sdc({clk2, propagated});
    for (int mm : {early, late})
    {
        SCOPED_TRACE(mm);
        const TimingPath plain = f.path("r2/D", mm);
        EXPECT_EQ(plain.check.sigmas, 0);
        EXPECT_EQ(plain.check.margin(), 0);
        f.statistical();
        f.vary(0.1);
        const TimingPath p = f.path("r2/D", mm);
        const double launch = squares(p.launch_clock, 0.1), data = squares(p.points, 0.1), capture = squares(p.capture_clock, 0.1);
        const double c0 = square(0.1 * p.launch_clock[2].arrival - 0.1 * p.launch_clock[0].arrival);
        EXPECT_EQ(f.name(p.launch_clock[2].vertex), "c0/Z");
        EXPECT_GT(c0, 0);
        expect_moment(p.check.arrival_spread.variance, launch + data);
        expect_moment(p.check.clock_spread.variance, capture);
        EXPECT_EQ(p.check.value_spread.variance, 0); // a ratio is of delays only
        expect_moment(p.check.shared_spread.variance, 2 * c0);
        expect_near(p.slack(), plain.slack() - 3 * std::sqrt(launch + data + capture - 2 * c0));
        expect_near(f.endpoint("r2/D", mm), p.slack());
        expect_moment(p.points.back().spread.variance, p.check.arrival_spread.variance);

        f.option("shared_clock_credit", "false");
        expect_near(f.path("r2/D", mm).slack(), plain.slack() - 3 * std::sqrt(launch + data + capture));
        f.option("statistical_sigmas", "1.5");
        expect_near(f.path("r2/D", mm).slack(), plain.slack() - 1.5 * std::sqrt(launch + data + capture));
        f.undo(4);
        EXPECT_EQ(f.path("r2/D", mm).slack(), plain.slack());
    }
}

// Which ratio a cell gets.
TEST(Statistical, Ratios)
{
    Varied f("tree", tree);
    f.sdc({clk2, propagated});
    f.statistical();
    const auto ratio = [&](const char *from, const char *to, int mm, int in, int out)
    {
        const EdgeId e = f.edge(from, to);
        const auto a = f.arrivals();
        return a->delays_ptr()->sigma(e, mm, in, out) / a->delays_ptr()->edge(e).delay[mm][in][out];
    };
    f.vary(0.05);
    EXPECT_DOUBLE_EQ(ratio("u/A", "u/Z", late, rise, fall), 0.05);
    // The largest of several.
    f.vary(0.02);
    f.vary(0.07, {}, LATE);
    EXPECT_DOUBLE_EQ(ratio("u/A", "u/Z", late, rise, fall), 0.07);
    EXPECT_DOUBLE_EQ(ratio("u/A", "u/Z", early, rise, fall), 0.05);
    // One that names the cell counts instead, even when smaller, where it applies.
    f.vary(0.01, {"INV_*"}, le::StaEarlyLate::BOTH, FALL);
    EXPECT_DOUBLE_EQ(ratio("u/A", "u/Z", late, rise, fall), 0.01);
    EXPECT_DOUBLE_EQ(ratio("u/A", "u/Z", late, fall, rise), 0.07);
    EXPECT_DOUBLE_EQ(ratio("c0/A", "c0/Z", late, rise, rise), 0.07);
    f.vary(0.2, {"sta_tt_0p9v/CKBUF_X1", "other/INV_X1"});
    EXPECT_DOUBLE_EQ(ratio("c0/A", "c0/Z", late, rise, rise), 0.2);
    EXPECT_DOUBLE_EQ(ratio("u/A", "u/Z", late, rise, fall), 0.01);
    EXPECT_TRUE(f.message("STA-VAR-003").contains("1 name(s) in the corner's cell variations match no library cell (first other/INV_X1)"));
    // Zero is a ratio too: known not to vary.
    f.vary(0, {"DFF_X1"});
    EXPECT_EQ(ratio("r1/CK", "r1/Q", late, rise, rise), 0);
    EXPECT_EQ(f.reported("STA-VAR-002"), 0u);
}

// A library's own tables count before any ratio: of each delay, and of the checks.
TEST(Statistical, LvfByHand)
{
    Varied f("tree", tree, {ocv_library()});
    f.sdc({clk2, propagated, "set_input_transition 0.1 [get_ports clk]"});
    f.lvf();
    f.option("statistical_timing", "off");
    const TimingPath plain = f.path("r2/D");
    f.statistical();
    f.vary(0.4); // on the first corner: not this one's
    const TimingPath p = f.path("r2/D");
    const auto &delays = *f.timed->arrivals().clocks().delays_ptr();
    // From the comments in the library, late; its slews are from 20 to 80 % of the ramp.
    const auto expected = [&](const std::vector<PathPoint> &points, std::size_t i, const Linear (&sigma)[2])
    { return sigma[points[i].rf](0.6 * points[i - 1].slew, delays.load(points[i].vertex, late, points[i].rf)); };
    const Linear buffer[2] = {{0.00145, 0.0115, 0.115}, {0.00162, 0.0108, 0.114}}, flop[2] = {{0.004, 0.006, 0.11}, {0.0042, 0.006, 0.108}},
                 inverter[2] = {{0.00115, 0.0105, 0.105}, {0.00126, 0.0096, 0.102}};
    ASSERT_EQ(p.points.size(), 5u);         // CK Q A Z D
    ASSERT_EQ(p.launch_clock.size(), 6u);   // clk c0/A c0/Z c1/A c1/Z CK
    EXPECT_NEAR(p.points[1].incr_spread.variance, square(expected(p.points, 1, flop)), 1e-9 * p.points[1].incr_spread.variance);
    EXPECT_NEAR(p.points[3].incr_spread.variance, square(expected(p.points, 3, inverter)), 1e-9 * p.points[3].incr_spread.variance);
    const double c0 = square(expected(p.launch_clock, 2, buffer)), c1 = square(expected(p.launch_clock, 4, buffer));
    EXPECT_NEAR(p.launch_clock.back().spread.variance, c0 + c1, 1e-9 * (c0 + c1));
    EXPECT_EQ(p.points[2].incr_spread.variance, 0); // a net
    // Setup: 0.0008 + 0.002 * clock slew + 0.004 * data slew, or 0.0009 + 0.0024 and 0.0036.
    const Linear setup[2] = {{0.0008, 0.002, 0}, {0.0009, 0.0024, 0}};
    const int rf = p.points.back().rf;
    const double of_check = setup[rf](0.6 * p.capture_clock.back().slew, 0) + (rf == rise ? 0.004 : 0.0036) * 0.6 * p.points.back().slew;
    EXPECT_NEAR(p.check.value_spread.variance, square(of_check), 1e-9 * square(of_check));
    expect_near(p.slack(), plain.slack() - 3 * std::sqrt(p.check.arrival_spread.variance + p.check.clock_spread.variance + p.check.value_spread.variance - p.check.shared_spread.variance));
    // Every arc has a table, whose use of the distance is still to come.
    EXPECT_EQ(f.reported("STA-VAR-002"), 0u);
    EXPECT_EQ(f.reported("STA-VAR-004"), 1u);
    // A ratio at this corner changes nothing where there are tables.
    {
        le::ext::WriteView view = f.session.write("ratio");
        ASSERT_TRUE(view.create_sta_cell_variation({.corner = view.root().get_sta_scenario(f.scenario)->corner, .ratio = 0.4}));
    }
    EXPECT_EQ(f.path("r2/D").slack(), p.slack());
}

// A delay the user gives varies by the ratio of it, or as the LVF table says; what is
// added doesn't, and neither changes how a check varies.
TEST(Statistical, Overrides)
{
    Varied f("tree", tree, {ocv_library()});
    f.sdc({clk2, propagated});
    f.statistical();
    f.vary(0.1);
    const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
    const auto delay = [&](double value, bool add)
    {
        EXPECT_TRUE(f.session.write("override").create_sta_delay_override(
            {.scenario = f.scenario, .kind = le::StaArcKind::CELL, .from = pin("u/A"), .to = pin("u/Z"), .add = add, .value = value}));
    };
    const TimingPath plain = f.path("r2/D");
    delay(0.2 * ns, false);
    TimingPath p = f.path("r2/D");
    expect_near(p.points[3].incr, 0.2 * ns);
    expect_moment(p.points[3].incr_spread.variance, square(0.02 * ns));
    f.undo();
    delay(0.03 * ns, true);
    p = f.path("r2/D");
    expect_near(p.points[3].incr, plain.points[3].incr + 0.03 * ns);
    expect_moment(p.points[3].incr_spread.variance, plain.points[3].incr_spread.variance);
    f.undo();
    f.lvf();
    const TimingPath tables = f.path("r2/D");
    EXPECT_GT(tables.check.value_spread.variance, 0);
    delay(0.2 * ns, false);
    EXPECT_TRUE(f.session.write("override").create_sta_check_override(
        {.scenario = f.scenario, .check = le::StaLibraryCheck::SETUP, .from = pin("r2/CK"), .to = pin("r2/D"), .value = 0.1 * ns}));
    p = f.path("r2/D");
    expect_near(p.points[3].incr, 0.2 * ns);
    expect_near(p.check.value, 0.1 * ns);
    EXPECT_EQ(p.points.back().rf, tables.points.back().rf);
    expect_moment(p.points[3].incr_spread.variance, tables.points[3].incr_spread.variance);
    expect_moment(p.check.value_spread.variance, tables.check.value_spread.variance);
}

// The path with the worst mean isn't the worst, and the largest variance is on
// yet another way to the pin.
TEST(Statistical, AnotherPathIsWorst)
{
    Varied f("meet", R"(
module meet (clk, d, e, q);
  input clk, d, e;
  output q;
  wire a, b, a1, a2, a3, a4, b1, n;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  DFF_X1 r2 (.D(e), .CK(clk), .Q(b));
  BUF_X1 u1 (.A(a), .Z(a1));
  BUF_X1 u2 (.A(a1), .Z(a2));
  BUF_X1 u3 (.A(a2), .Z(a3));
  BUF_X1 u4 (.A(a3), .Z(a4));
  XOR2_X1 x (.A(b), .B(b), .Z(b1));
  NAND2_X1 g (.A(a4), .B(b1), .Z(n));
  DFF_X1 r3 (.D(n), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]"});
    EXPECT_EQ(f.name(f.path("r3/D").points.front().vertex), "r1/CK");
    f.statistical();
    f.vary(0);
    f.vary(0.4, {"XOR2_X1"});
    const TimingPath p = f.path("r3/D");
    EXPECT_EQ(f.name(p.points.front().vertex), "r2/CK");
    EXPECT_LT(p.slack(), 0);
    const TimingPath other = f.path("r3/D", late, "r1/CK");
    EXPECT_LT(other.check.mean_slack(), p.check.mean_slack());
    EXPECT_EQ(other.check.variance(), 0);
    // Exact: neither path has the worst mean with the largest variance.
    expect_near(f.endpoint("r3/D"), p.slack());
    // Above the threshold the slack is a bound, which is that.
    f.option("shared_clock_credit_below", "-9");
    f.sdc({"set_max_delay 0.01 -to [get_ports q]"}); // worse, so that r3/D isn't worked out
    f.sdc({"group_path -name out -to [get_ports q]"});
    f.sdc({"group_path -name out -to [get_pins r3/D]"});
    EXPECT_LE(f.endpoint("r3/D"), p.slack() + 1e-20);
}

// At each stage a slow, exact cell or a fast one that varies: what the slow one takes
// longer is as many times the other's variance at every stage, so that of the ways through
// them all none is worse than another whatever comes before.
TEST(Statistical, TooManyToFollow)
{
    constexpr int stages = 20;
    constexpr double ratio = 0.3;
    std::string library = "library (many) {\n  time_unit : \"1ns\"; capacitive_load_unit (1, pf);\n", modules, body;
    const auto cell = [&](const std::string &name, std::vector<std::string> inputs, double delay)
    {
        std::string pins, arcs;
        for (const std::string &in : inputs)
        {
            pins += std::format("    pin ({}) {{ direction : input; capacitance : 0.002; }}\n", in);
            arcs += std::format("      timing () {{ related_pin : \"{0}\"; cell_rise (scalar) {{ values (\"{1}\"); }} cell_fall (scalar) {{ values (\"{1}\"); }}\n"
                                "        rise_transition (scalar) {{ values (\"0.02\"); }} fall_transition (scalar) {{ values (\"0.02\"); }} }}\n",
                                in, delay);
        }
        library += std::format("  cell ({}) {{\n{}    pin (Z) {{ direction : output; function : \"{}\"; max_capacitance : 1;\n{}    }}\n  }}\n", name, pins,
                               inputs.size() == 1 ? "A" : "A * B", arcs);
        modules += inputs.size() == 1 ? std::format("module {} (A, Z);\n  input A;\n  output Z;\nendmodule\n", name)
                                      : std::format("module {} (A, B, Z);\n  input A, B;\n  output Z;\nendmodule\n", name);
    };
    cell("JOIN", {"A", "B"}, 0.01);
    for (int i = 0; i < stages; ++i)
    {
        const double fast = 0.05 + 0.0037 * i, variance = ratio * fast * ratio * fast;
        cell(std::format("FAST{}", i), {"A"}, fast);
        cell(std::format("SLOW{}", i), {"A"}, fast + 25 * variance);
        body += std::format("  wire a{0}, b{0}, n{1};\n  SLOW{0} u{0} (.A(n{0}), .Z(a{0}));\n  FAST{0} v{0} (.A(n{0}), .Z(b{0}));\n"
                            "  JOIN g{0} (.A(a{0}), .B(b{0}), .Z(n{1}));\n",
                            i, i + 1);
    }
    Varied f("many", modules + std::format("module many (clk, d, q);\n  input clk, d;\n  output q;\n  wire n0;\n  DFF_X1 r (.D(d), .CK(clk), .Q(n0));\n{}"
                                           "  DFF_X1 s (.D(n{}), .CK(clk), .Q(q));\nendmodule\n", body, stages), {library + "}\n"});
    f.sdc({"create_clock -name clk -period 0.5 [get_ports clk]"});
    f.statistical();
    f.vary(0);
    f.vary(ratio, {"FAST*"});
    const double bound = f.endpoint("s/D");
    EXPECT_EQ(f.reported("STA-VAR-006"), 1u);
    const TimingPath p = f.path("s/D");
    EXPECT_LT(p.slack(), 0);
    EXPECT_LT(bound, p.slack());
    EXPECT_GT(bound, 2 * p.slack());
}

// One endpoint checked against two pins of a clock: a way there that doesn't vary, but
// gives some paths credit, and one that varies. The worst path is the endpoint's own slack.
TEST(Statistical, ChecksAgainstTwoClockPins)
{
    const std::string library = R"(library (two) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (TWO_X1) {
    pin (C1) { direction : input; clock : true; capacitance : 0.002; }
    pin (C2) { direction : input; clock : true; capacitance : 0.002; }
    pin (D) { direction : input; capacitance : 0.002;
      timing () { related_pin : "C1"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.01"); } fall_constraint (scalar) { values ("0.01"); } }
      timing () { related_pin : "C2"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.01"); } fall_constraint (scalar) { values ("0.01"); } } }
  }
}
)";
    const std::string design = R"(
module TWO_X1 (C1, C2, D);
  input C1, C2, D;
endmodule
module two (clk, d);
  input clk, d;
  wire k, v, a, b, x, n;
  BUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(clk), .Z(v));
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  DFF_X1 r2 (.D(d), .CK(k), .Q(b));
  BUF_X1 u (.A(a), .Z(x));
  NAND2_X1 g (.A(x), .B(b), .Z(n));
  TWO_X1 t (.C1(k), .C2(v), .D(n));
endmodule
)";
    Varied f("two", design, {library});
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", propagated, "set_timing_derate -late 1.4", "set_timing_derate -early 0.6"});
    f.option("shared_clock_credit_below", "100");
    f.statistical();
    f.vary(0);
    f.vary(0.1, {"CKBUF_X1"});
    int varied = 0, exact = 0;
    for (int late_clock = 0; late_clock < 12; ++late_clock)
        for (int slow = 0; slow < 12; ++slow)
        {
            f.sdc({std::format("set_load {} [get_nets v]", 0.01 * late_clock).c_str(), std::format("set_load {} [get_nets a]", 0.003 * slow).c_str()});
            const TimingPath p = f.path("t/D");
            expect_near(p.slack(), f.endpoint("t/D"));
            ++(p.check.clock_spread.variance > 0 ? varied : exact);
            f.undo(2);
        }
    EXPECT_GT(varied, 10);
    EXPECT_GT(exact, 10);
}

// Which part of the slack each kind of derate scales.
TEST(Statistical, Derates)
{
    Varied f("tree", tree, {ocv_library()});
    f.sdc({clk2, propagated});
    f.lvf();
    f.statistical();
    const TimingPath plain = f.path("r2/D");
    const double data = plain.check.arrival_spread.variance - plain.launch_clock.back().spread.variance;
    const auto with = [&](const char *command)
    {
        f.sdc({command});
        const TimingPath p = f.path("r2/D");
        f.undo();
        EXPECT_EQ(f.path("r2/D").slack(), plain.slack());
        return p;
    };
    // The mean only.
    TimingPath p = with("set_timing_derate -late -data -cell_delay 1.5");
    EXPECT_GT(p.check.arrival, plain.check.arrival * 1.2);
    EXPECT_EQ(p.check.variance(), plain.check.variance());
    // Both.
    const double mean = p.check.arrival;
    p = with("set_timing_derate -late -data -cell_delay -pocvm_guardband 1.5");
    expect_near(p.check.arrival, mean);
    expect_moment(p.check.arrival_spread.variance, plain.launch_clock.back().spread.variance + 2.25 * data);
    // The deviation only.
    p = with("set_timing_derate -late -data -cell_delay -pocvm_coefficient_scale_factor 1.5");
    expect_near(p.check.arrival, plain.check.arrival);
    expect_moment(p.check.arrival_spread.variance, plain.launch_clock.back().spread.variance + 2.25 * data);
    // Of a check.
    p = with("set_timing_derate -late -cell_check -pocvm_coefficient_scale_factor 2");
    expect_near(p.check.value, plain.check.value);
    expect_moment(p.check.value_spread.variance, 4 * plain.check.value_spread.variance);
    p = with("set_timing_derate -late -cell_check -pocvm_guardband 2");
    expect_near(p.check.value, 2 * plain.check.value);
    expect_moment(p.check.value_spread.variance, 4 * plain.check.value_spread.variance);
    // A plain one of the same delays multiplies the guardband's mean.
    f.sdc({"set_timing_derate -late -data -cell_delay 1.2"});
    const TimingPath derated = f.path("r2/D");
    f.sdc({"set_timing_derate -late -data -cell_delay -pocvm_guardband 1.5"});
    p = f.path("r2/D");
    const double launch = plain.launch_clock.back().arrival, cells = plain.check.arrival - launch;
    expect_near(derated.check.arrival, launch + 1.2 * cells);
    expect_near(p.check.arrival, launch + 1.2 * 1.5 * cells);
    expect_moment(p.check.arrival_spread.variance, plain.launch_clock.back().spread.variance + 2.25 * data);
    f.undo(2);

    // What STA can't apply.
    const auto refuses = [&](const char *command)
    {
        f.sdc({command});
        EXPECT_TRUE(f.refused().starts_with("STA-SRC-019")) << command << ": " << f.refused();
        f.undo();
        EXPECT_EQ(f.refused(), "") << command;
    };
    refuses("set_timing_derate -late -pocvm_subtract_sigma_factor_from_nominal 1.1");
    refuses("set_timing_derate -late -pocvm_guardband -pocvm_coefficient_scale_factor 1.1");
    refuses("set_timing_derate -late -pocvm_guardband -increment 0.1");
    refuses("set_timing_derate -late -pocvm_guardband 1.1 [get_nets a]");
    f.sdc({"set_timing_derate -late -pocvm_guardband 1.1"});
    EXPECT_EQ(f.refused(), "");
    f.option("statistical_timing", "false");
    EXPECT_TRUE(f.refused().starts_with("STA-SRC-019")) << f.refused();
}

// Data that comes to an open latch goes on as late as it may come, and exactly then.
TEST(Statistical, Latches)
{
    Varied f("one", R"(
module one (clk, d, q, y);
  input clk, d;
  output q, y;
  wire w, a;
  BUF_X1 u (.A(d), .Z(w));
  LATCH_X1 l (.D(w), .G(clk), .Q(a));
  DFF_X1 r (.D(a), .CK(clk), .Q(q));
  BUF_X1 b (.A(a), .Z(y));
endmodule
)");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]", "set_input_delay 3 -clock clk -clock_fall [get_ports d]"});
    // The rising data's check.
    const auto check = [&]
    {
        for (const Check &c : f.at("l/D", CheckKind::setup))
            if (c.rf == rise)
                return c;
        ADD_FAILURE();
        return Check{};
    };
    const Check before = check();
    const TimingPath next = f.path("r/D");
    EXPECT_EQ(next.start, Fanin::Kind::borrow);
    f.statistical();
    f.vary(0.2);
    const Check c = check();
    const double margin = 3 * std::sqrt(c.arrival_spread.variance);
    EXPECT_GT(margin, 0);
    expect_near(c.arrival, before.arrival);
    expect_near(c.borrowed(), before.borrowed() + margin);
    expect_near(c.slack(), before.slack() - margin); // the clock is the port's
    const TimingPath p = f.path("r/D");
    EXPECT_EQ(p.start, Fanin::Kind::borrow);
    // What came before the latch is in the mean, and only the rest varies.
    const double own = squares(p.points, 0.2);
    expect_moment(p.check.arrival_spread.variance, own);
    if (p.points.front().rf == rise)
        expect_near(p.borrowed, c.borrowed());
    EXPECT_GT(p.borrowed, next.borrowed);
    EXPECT_LT(p.slack(), next.slack() - 3 * std::sqrt(own));
}

// A pulse loses what both its edges vary by.
TEST(Statistical, Pulses)
{
    Varied f("tree", tree);
    f.sdc({clk2, propagated, "set_min_pulse_width 0.1 [get_clocks clk]"});
    f.option("shared_clock_credit", "false");
    const auto high = [&]
    {
        const Slacks &s = f.slacks();
        le::ext::ReadView view = f.session.read();
        for (const PulseCheck &c : check_pulses(view.root(), s, 0b111, true, nullptr, nullptr).checks)
            if (f.netlist->pin_name(c.pin) == "r1/CK" && c.kind == PulseKind::high)
                return c;
        ADD_FAILURE();
        return PulseCheck{};
    };
    const auto text = [&]
    {
        le::ext::ReadView view = f.session.read();
        return sta::report::pulses(*f.engine, view, std::vector<std::string>{"-with_passing"}, "2026-01-02 03:04:05").value_or("");
    };
    const PulseCheck plain = high();
    EXPECT_EQ(plain.variation, 0);
    EXPECT_FALSE(text().contains("Variation")) << text();
    f.statistical();
    f.vary(0.2);
    const PulseCheck varied = high();
    const auto a = f.arrivals();
    const int point = a->network().point(0, a->network().graph().vertex(f.netlist->find_pin("r1/CK"), true));
    const double both = a->spread(0, point, late, rise, rise).variance + a->spread(0, point, early, fall, fall).variance;
    EXPECT_GT(both, 0);
    expect_near(varied.variation, 3 * std::sqrt(both));
    expect_near(varied.slack(), plain.slack() - varied.variation);
    EXPECT_TRUE(text().contains("Variation")) << text();
}

// A net switches as early and as late as its driver may.
TEST(Statistical, CrosstalkWindows)
{
    Varied f("chain");
    f.sdc({"create_clock -name v -period 10", "set_input_delay -min 1 -clock v [get_ports in]", "set_input_delay -max 3 -clock v [get_ports in]"});
    const auto window = [&](const char *net)
    {
        le::ext::ReadView view = f.session.read();
        const auto arrivals = f.engine->arrivals(view, f.scenario);
        EXPECT_TRUE(arrivals);
        const auto w = sta::si::Windows(view.root(), *arrivals, {}).switching(f.netlist->find_net(net), rise);
        EXPECT_EQ(w.ranges.size(), 1u);
        return std::pair(w.ranges.front().first, w.ranges.front().last);
    };
    const auto in = window("in"), n1 = window("n1");
    f.statistical();
    f.vary(0.2);
    EXPECT_EQ(window("in"), in); // an input delay doesn't vary
    double sigma = 0;
    for (int i : {rise, fall})
        sigma = std::max(sigma, f.arrivals()->delays_ptr()->sigma(f.edge("u1/A", "u1/Z"), late, i, rise));
    ASSERT_GT(sigma, 0);
    expect_near(window("n1").first, n1.first - 3 * sigma);
    expect_near(window("n1").second, n1.second + 3 * sigma);
}

// Nobody has to ask for it: a library with LVF tables is enough, or a ratio.
TEST(Statistical, OnceRead)
{
    Varied f("tree", tree, {ocv_library()});
    f.sdc({clk2, propagated});
    // The corner's library has no such tables, and another corner's don't matter.
    EXPECT_EQ(f.path("r2/D").check.sigmas, 0);
    EXPECT_EQ(f.reported("STA-VAR-012") + f.reported("STA-VAR-002"), 0u);
    f.lvf();
    const auto automatic = f.see();
    EXPECT_EQ(f.path("r2/D").check.sigmas, 3);
    EXPECT_GT(f.path("r2/D").check.margin(), 0);
    EXPECT_EQ(f.reported("STA-VAR-012"), 1u);
    f.statistical();
    EXPECT_TRUE(f.see() == automatic);
    EXPECT_EQ(f.reported("STA-VAR-012"), 1u); // asked for: nothing to say
    f.option("statistical_timing", "off");
    const auto exact = f.see();
    EXPECT_FALSE(exact == automatic);
    EXPECT_EQ(f.path("r2/D").check.sigmas, 0);
    f.option("statistical_timing", "auto");
    EXPECT_TRUE(f.see() == automatic);

    // A ratio is as good as a table, and goes with it.
    Varied g("tree", tree);
    g.sdc({clk2, propagated});
    const auto plain = g.see();
    EXPECT_EQ(g.path("r2/D").check.sigmas, 0);
    g.vary(0.1);
    EXPECT_EQ(g.path("r2/D").check.sigmas, 3);
    EXPECT_FALSE(g.see() == plain);
    g.undo();
    EXPECT_EQ(g.path("r2/D").check.sigmas, 0);
    EXPECT_TRUE(g.see() == plain);
    // Resizing away the only cell that varies turns it off again, and back.
    g.vary(0.1, {"INV_X1"});
    EXPECT_EQ(g.path("r2/D").check.sigmas, 3);
    const auto varied = g.see();
    g.swap("u", "INV_X2");
    EXPECT_EQ(g.path("r2/D").check.sigmas, 0);
    g.undo();
    EXPECT_EQ(g.path("r2/D").check.sigmas, 3);
    EXPECT_TRUE(g.see() == varied);
    g.undo();
    // One for cells that aren't there is no error, unless statistical timing was asked for.
    g.vary(0.1, {"NAND2_X1"});
    EXPECT_EQ(g.refused(), "");
    g.statistical();
    EXPECT_TRUE(g.refused().starts_with("STA-VAR-001")) << g.refused();
}

// The same cells with and without LVF tables: which count would be anyone's guess.
TEST(Statistical, OneModelOfEachCell)
{
    Varied f("tree", tree, {ocv_library()});
    f.sdc({clk2, propagated});
    EXPECT_EQ(f.refused(), "");
    for (const std::vector<std::string> &names : std::vector<std::vector<std::string>>{{}, {"sta_tt_0p9v", "sta_tt_0p9v_ocv"}, {"sta_tt_0p9v_ocv", "sta_tt_0p9v"}})
    {
        f.use(names);
        const std::string text = f.refused();
        EXPECT_TRUE(text.starts_with("STA-DLY-012 ") && text.contains("sta_tt_0p9v (NLDM)") && text.contains("sta_tt_0p9v_ocv (LVF)")) << text;
        EXPECT_EQ(f.refused(), text);
        f.undo();
        EXPECT_EQ(f.refused(), "");
    }
    f.lvf();
    EXPECT_EQ(f.refused(), "");
}

// One that has moments but no `ocv_sigma` tables is of LVF too.
TEST(Statistical, MomentsAreLvf)
{
    std::string text = with_moments(standard_library());
    text.replace(text.find("library (sta_tt_0p9v)"), 21, "library (sta_moments)");
    Varied f("tree", tree, {text});
    f.sdc({clk2, propagated});
    const std::string both = f.refused();
    EXPECT_TRUE(both.starts_with("STA-DLY-012 ") && both.contains("sta_tt_0p9v (NLDM)") && both.contains("sta_moments (LVF)")) << both;
    f.use({"sta_moments"});
    EXPECT_NE(f.path("r2/D").check.spread().third, 0);
    f.undo();
    f.use({"sta_tt_0p9v"});
    EXPECT_EQ(f.path("r2/D").check.sigmas, 0);
}

// The library that says how cells vary may come after timing was asked for, for every corner without a list.
TEST(Statistical, FollowsTheLibrariesRead)
{
    Varied f("tree", tree);
    f.sdc({clk2, propagated});
    const auto plain = f.see();
    const auto read = [&](const std::string &text)
    {
        const auto path = std::filesystem::temp_directory_path() / std::format("sta_statistical_{}.lib", getpid());
        std::ofstream(path) << text;
        const std::vector<std::string> files{path.string()};
        le::ext::WriteView view = f.session.write("read");
        ASSERT_TRUE(liberty::load_libraries(view, liberty::build_files(files), files));
        std::filesystem::remove(path);
    };
    // The same library with tables of deviations, under the name it has.
    const auto named = [](std::string text, const std::string &from, const std::string &to)
    {
        for (std::size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size())
            text.replace(at, from.size(), to);
        return text;
    };
    read(named(ocv_library(), "sta_tt_0p9v_ocv", "sta_tt_0p9v"));
    const auto varied = f.see();
    EXPECT_EQ(f.path("r2/D").check.sigmas, 3);
    EXPECT_FALSE(varied == plain);
    read(sta::test::standard_library());
    EXPECT_EQ(f.path("r2/D").check.sigmas, 0);
    EXPECT_TRUE(f.see() == plain);
}

// Setup and hold times without tables count as exact, and that is said.
TEST(Statistical, ExactChecks)
{
    Varied f("tree", tree, {ocv_library()});
    f.sdc({clk2, propagated});
    f.vary(0.1); // cells' delays only
    f.slacks();
    EXPECT_TRUE(f.message("STA-VAR-013").contains("how 4 setup, hold, recovery or removal time(s) vary (first at r1/D)")) << f.message("STA-VAR-013");
    const auto told = f.reported("STA-VAR-013");
    EXPECT_GT(told, 0u);
    f.option("statistical_timing", "off");
    f.slacks();
    EXPECT_EQ(f.reported("STA-VAR-013"), told);
    // This library has them.
    f.option("statistical_timing", "auto");
    f.lvf();
    EXPECT_GT(f.path("r2/D").check.value_spread.variance, 0);
    EXPECT_EQ(f.reported("STA-VAR-013"), told);
}

TEST(Statistical, Refused)
{
    Varied f("tree", tree);
    f.sdc({clk2, propagated});
    // Nothing says how much any cell varies.
    f.statistical();
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-001")) << f.refused();
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-001"));
    f.vary(0.1, {"NAND2_X1"}); // not in the design
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-001")) << f.refused();
    f.vary(0.1, {"INV_X1"});
    EXPECT_EQ(f.refused(), "");
    EXPECT_TRUE(f.message("STA-VAR-002").contains("5 of 6 cell arc(s)")) << f.message("STA-VAR-002");
    f.undo();
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-001"));
    f.undo(2);
    EXPECT_EQ(f.refused(), "");
    // An option nothing applies yet.
    f.option("statistical_transitions", "true");
    EXPECT_TRUE(f.refused().starts_with("STA-VAR-005") && f.refused().contains("statistical_transitions")) << f.refused();
    f.undo();
    EXPECT_EQ(f.refused(), "");
    le::ext::WriteView view = f.session.write("bad");
    const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
    for (const le::StaCellVariationData &bad : {le::StaCellVariationData{.corner = corner, .ratio = -0.1}, le::StaCellVariationData{.corner = corner, .ratio = 1.1},
                                                le::StaCellVariationData{.corner = corner, .ratio = std::nan("")},
                                                le::StaCellVariationData{.corner = corner, .cells = {"INV_X1", ""}, .ratio = 0.1}})
    {
        const auto made = view.create_sta_cell_variation(bad);
        ASSERT_FALSE(made);
        EXPECT_TRUE(made.error().contains("STA-SCN-014")) << made.error();
    }
    const auto good = view.create_sta_cell_variation({.corner = corner, .ratio = 0.1});
    ASSERT_TRUE(good);
    EXPECT_FALSE(view.update_sta_cell_variation(*good, {.ratio = 2}));
}

// Read, change one thing the kept slacks depend on, read again; then undo it,
// redo it and undo it.
TEST(Statistical, FollowsEachDependency)
{
    Varied f("tree", tree, {ocv_library()});
    f.sdc({clk2, propagated});
    f.statistical();
    const auto every = f.vary(0.1);
    const auto named = f.vary(0.2, {"INV_X1"});
    const std::vector<double> base = f.see();
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = f.see();
        EXPECT_FALSE(changed == base);
        f.undo();
        EXPECT_TRUE(f.see() == base);
        f.redo();
        EXPECT_TRUE(f.see() == changed);
        f.undo();
        EXPECT_TRUE(f.see() == base);
    };
    const auto update = [&](le::StaCellVariationId id, le::StaCellVariationChanges changes)
    {
        return [&f, id, changes]
        {
            le::ext::WriteView view = f.session.write("update");
            ASSERT_TRUE(view.update_sta_cell_variation(id, changes));
        };
    };
    follows("statistical_timing", [&] { f.option("statistical_timing", "false"); });
    // (Nothing changes with auto, as the corner has variations.)
    f.option("statistical_timing", "auto");
    EXPECT_TRUE(f.see() == base);
    f.undo();
    follows("statistical_sigmas", [&] { f.option("statistical_sigmas", "2"); });
    follows("a new variation", [&] { f.vary(0.3, {"DFF_X1"}); });
    follows("a deleted one",
            [&]
            {
                le::ext::WriteView view = f.session.write("delete");
                ASSERT_TRUE(view.delete_sta_cell_variation(named));
            });
    follows("its ratio", update(every, {.ratio = 0.15}));
    follows("its cells", update(named, {.cells = std::vector<std::string>{"CKBUF_X1"}}));
    follows("early or late", update(named, {.early_late = EARLY}));
    follows("rise or fall", update(named, {.rf = RISE}));
    follows("the corner", [&] { f.lvf(); });
    follows("a delay", [&] { f.sdc({"set_load 0.05 [get_nets b]"}); });
    follows("a plain derate", [&] { f.sdc({"set_timing_derate -late 1.1 [get_cells u]"}); });
    follows("a guardband", [&] { f.sdc({"set_timing_derate -late -pocvm_guardband 1.1 [get_cells u]"}); });
    follows("a scale of the deviation", [&] { f.sdc({"set_timing_derate -late -pocvm_coefficient_scale_factor 1.1 [get_cells u]"}); });
    follows("the shared part", [&] { f.option("shared_clock_credit", "false"); });
    follows("a cell", [&] { f.swap("u", "INV_X2"); });
    // Off, a variation is no input: nothing is worked out again.
    f.option("statistical_timing", "false");
    f.slacks();
    f.vary(0.3);
    f.slacks();
    const auto worked = f.engine->worked(f.scenario);
    EXPECT_FALSE(worked.delays_full || worked.clocks_full || worked.arrivals_full || worked.slacks_full);
    EXPECT_EQ(worked.delays + worked.arrivals + worked.required, 0u);
}

// The lines of a report add up to its slack, and the column has each cell's.
TEST(Statistical, Report)
{
    Varied f("tree", tree);
    f.sdc({clk2, propagated});
    EXPECT_FALSE(f.report({"-to", "r2/D"}).contains("standard deviation"));
    f.statistical();
    f.vary(0.1);
    const std::string plain = f.report({"-to", "r2/D", "-digits", "6"});
    const Check c = f.path("r2/D").check;
    EXPECT_TRUE(plain.contains(std::format("{:.6f}   3 standard deviations of {:.6f}, without the shared clock path's", -c.margin() / ns, std::sqrt(c.variance()) / ns))) << plain;
    EXPECT_FALSE(plain.contains("Sigma")) << plain;
    const std::string with = f.report({"-to", "r2/D", "-columns", "sigma", "-digits", "6"});
    EXPECT_TRUE(with.contains("Sigma")) << with;
    const TimingPath p = f.path("r2/D");
    for (const PathPoint &x : p.points)
        if (x.edge != sta::graph::none && x.incr_spread.variance > 0)
            EXPECT_TRUE(with.contains(std::format("{:.6f}", std::sqrt(x.incr_spread.variance) / ns))) << with;
}

namespace
{
    // The tree with moments of every delay and check, propagated and statistical.
    struct Skewed : Varied
    {
        Skewed() : Varied("tree", tree, {with_moments(standard_library())})
        {
            sdc({clk2, propagated});
            statistical();
        }
        // At three standard deviations a skewness (of a cube root) counts up to 2.35 * 3 / 8.
        static double third(const Moments &m, double sigma) { return std::clamp(std::pow(m.skew, 3), -0.88125, 0.88125) * std::pow(sigma, 3); }
        std::string cell(const PathPoint &p) const
        {
            const std::string pin = name(p.vertex);
            return netlist->instances()[netlist->find_instance(pin.substr(0, pin.rfind('/')))].shape->name;
        }
        // What with_moments() gives the cells of a way timed with plain tables, as early or late times.
        void add(const std::vector<PathPoint> &plain, int mm, double &shift, Spread &spread) const
        {
            for (std::size_t i = 1; i < plain.size(); ++i)
                if (name(plain[i].vertex).ends_with("/Z") || name(plain[i].vertex).ends_with("/Q"))
                {
                    const Moments m = moments_of(cell(plain[i]), plain[i].rf == fall, mm == late);
                    const double sigma = m.deviation * plain[i].incr;
                    shift += m.shift * plain[i].incr;
                    spread += {square(sigma), (mm == late ? 1 : -1) * third(m, sigma)};
                }
        }
    };
}

// Means, squares and cubes of the library's moments add up along both clocks and the data.
TEST(Statistical, MomentsByHand)
{
    Skewed f;
    for (int mm : {early, late})
    {
        SCOPED_TRACE(mm);
        const TimingPath p = f.path("r2/D", mm);
        // The same path under other options, which needn't be the worst there.
        const auto again = [&]
        {
            for (const TimingPath &x : find_paths(f.slacks(), {.to = f.set({"r2/D"}), .setup = mm == late, .hold = mm == early, .max_paths = 9, .nworst = 9}))
                if (std::ranges::equal(x.points, p.points, [](const PathPoint &a, const PathPoint &b) { return a.vertex == b.vertex && a.rf == b.rf; }))
                    return x;
            return TimingPath{};
        };
        f.option("statistical_timing", "off");
        const TimingPath plain = again();
        f.undo();
        ASSERT_EQ(plain.points.size(), p.points.size());
        double launch = 0, data = 0, capture = 0, both = 0, unused = 0;
        Spread launched, along, captured, shared;
        f.add(plain.launch_clock, mm, launch, launched);
        f.add(plain.points, mm, data, along);
        f.add(plain.capture_clock, 1 - mm, capture, captured);
        // What the clocks share: the first buffer, as each has it.
        const std::vector<PathPoint> c0(plain.launch_clock.begin(), plain.launch_clock.begin() + 3);
        EXPECT_EQ(f.name(c0.back().vertex), "c0/Z");
        f.add(c0, mm, both, shared);
        f.add(c0, 1 - mm, unused, shared);
        const Moments check = moments_of("DFF_X1", p.points.back().rf == fall, mm == late, true);
        const double of_check = check.deviation * check_unit * ns, longer = check.shift * check_unit * ns;

        expect_near(p.check.arrival, plain.check.arrival + launch + data);
        expect_moment(p.check.arrival_spread.variance, (launched + along).variance);
        expect_moment(p.check.arrival_spread.third, (launched + along).third);
        expect_moment(p.check.clock_spread.variance, captured.variance);
        expect_moment(p.check.clock_spread.third, captured.third);
        expect_moment(p.check.shared_spread.variance, shared.variance);
        expect_moment(p.check.shared_spread.third, shared.third);
        expect_near(p.check.value, plain.check.value + longer);
        expect_moment(p.check.value_spread.variance, square(of_check));
        expect_moment(p.check.value_spread.third, std::pow(check.skew * of_check, 3));

        const Spread all = launched + along + captured + Spread{square(of_check), std::pow(check.skew * of_check, 3)} - shared;
        EXPECT_NE(all.third, 0);
        const double mean = plain.slack() + (mm == late ? capture - launch - data : launch + data - capture) - longer;
        expect_near(p.slack(), mean - 3 * std::sqrt(all.variance) - 8.0 / 6 * all.third / all.variance);
        expect_near(f.endpoint("r2/D", mm), p.slack());

        // At one standard deviation skewness counts for nothing, the mean shift still does.
        f.option("statistical_sigmas", "1");
        expect_near(again().slack(), mean - std::sqrt(all.variance));
        f.undo();
        // Without the option nothing of it counts, but the corner's ratios do.
        f.option("lvf_moments", "false");
        f.vary(0.1);
        const TimingPath without = again();
        ASSERT_EQ(without.points.size(), p.points.size());
        expect_near(without.check.arrival, plain.check.arrival);
        EXPECT_EQ(without.check.spread().third, 0);
        expect_moment(without.points[1].incr_spread.variance, square(0.1 * plain.points[1].incr));
        f.undo(2);
        EXPECT_EQ(f.path("r2/D", mm).slack(), p.slack());
    }
}

// Sums of moments, and how much of them a slack allows for, against sampled skewed delays.
TEST(Statistical, MarginsAgainstSamples)
{
    constexpr std::size_t samples = 1000000;
    for (const double skewness : {-0.5, -0.3, 0.3, 0.5})
    {
        std::mt19937_64 random(61);
        std::normal_distribution<double> normal;
        // A skew-normal delay |x|·d + y·√(1-d²) with this skewness, for normal x and y.
        const double ratio = std::cbrt(2 * std::abs(skewness) / (4 - std::numbers::pi)); // of its mean to its deviation
        const double mean = std::copysign(ratio / std::sqrt(1 + square(ratio)), skewness), deviation = std::sqrt(1 - square(mean));
        const double d = mean * std::sqrt(std::numbers::pi / 2);
        std::vector<double> sums(samples);
        Spread spread;
        for (int stage = 0; stage < 6; ++stage)
        {
            const double sigma = 1 + 0.2 * stage;
            spread += {square(sigma), std::pow(std::cbrt(skewness) * sigma, 3)};
            for (double &sum : sums)
            {
                const double x = std::abs(normal(random)), y = normal(random);
                sum += sigma * (d * x + std::sqrt(1 - d * d) * y - mean) / deviation;
            }
        }
        for (const double sigmas : {1.0, 1.5, 2.0, 3.0})
        {
            const auto beyond = sums.begin() + static_cast<std::ptrdiff_t>(samples * 0.5 * std::erfc(-sigmas / std::sqrt(2.0)));
            std::ranges::nth_element(sums, beyond);
            const double allowed = margin(sigmas, spread);
            // (Nothing is made of the skewness at one deviation, where it hardly matters.)
            EXPECT_NEAR(allowed, *beyond, 0.01 * *beyond) << skewness << " " << sigmas;
        }
    }
}

// The bound that meeting ways, and searches, rely on: more of either is never better.
TEST(Statistical, MarginsGrowWithEither)
{
    for (const double sigmas : {0.5, 1.0, 1.5, 2.0, 3.0, 3.31, 4.0, 6.0})
        for (double variance = 0.05; variance < 3; variance *= 1.3)
            for (double skew = -1.4; skew <= 1.4; skew += 0.05)
            {
                const Spread s{variance, skew * std::pow(variance, 1.5)};
                const double at = margin(sigmas, s);
                for (const double more : {0.001, 0.1, 2.0})
                {
                    EXPECT_GE(margin(sigmas, {s.variance + more, s.third}), at - 1e-12) << sigmas << " " << variance << " " << skew;
                    EXPECT_GE(margin(sigmas, {s.variance, s.third + more}), at - 1e-12) << sigmas << " " << variance << " " << skew;
                }
            }
    // Nor is there ever more of it without a part, such as the clocks' shared one.
    for (const double sigmas : {1.0, 1.5, 2.0, 2.7, 3.0, 4.0, 6.0})
        for (const double skew : {-1.0, -0.5, 0.0, 0.5, 1.0})
            for (const double other : {-1.0, -0.5, 0.0, 0.5, 1.0})
                for (double part = 0.001; part < 100; part *= 1.1)
                {
                    const Spread rest = limited({1, skew}, sigmas), shared = limited({part, other * std::pow(part, 1.5)}, sigmas);
                    EXPECT_GE(margin(sigmas, rest + shared), margin(sigmas, rest) - 1e-12) << sigmas << " " << skew << " " << other << " " << part;
                }
    EXPECT_EQ(margin(3, {4, 0}), 6);
    EXPECT_EQ(margin(3, {}), 0);
    EXPECT_EQ(margin(0, {1, 0.5}), 0);
}

// A library with a mean shift alone: it counts, with the corner's ratio of the delay in the tables.
TEST(Statistical, MeanShiftWithRatios)
{
    std::string text = with_moments(standard_library());
    for (const std::string group : {"ocv_std_dev_", "ocv_skewness_"})
        for (std::size_t at = text.find(group); at != std::string::npos; at = text.find(group, at))
        {
            const std::size_t end = text.find("\n        }\n", at) + 11;
            text.erase(at, end - at);
        }
    Varied f("tree", tree, {text});
    f.sdc({clk2, propagated});
    const TimingPath plain = f.path("r2/D"); // nothing says how anything varies
    EXPECT_EQ(plain.check.sigmas, 0);
    f.vary(0.1);
    const TimingPath p = f.path("r2/D");
    ASSERT_EQ(p.points.back().rf, plain.points.back().rf);
    expect_near(p.points[3].incr, plain.points[3].incr * (1 + moments_of("INV_X1", p.points[3].rf == fall, true).shift));
    expect_moment(p.points[3].incr_spread.variance, square(0.1 * plain.points[3].incr));
    EXPECT_EQ(p.check.spread().third, 0);
    expect_near(p.check.value - plain.check.value, 0.02 * check_unit * ns);
}

// An overridden delay or check is taken as the mean; it varies as the library says.
TEST(Statistical, MomentsOfOverrides)
{
    Skewed f;
    const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
    const TimingPath before = f.path("r2/D");
    EXPECT_TRUE(f.session.write("override").create_sta_delay_override(
        {.scenario = f.scenario, .kind = le::StaArcKind::CELL, .from = pin("u/A"), .to = pin("u/Z"), .add = false, .value = 0.2 * ns}));
    TimingPath p = f.path("r2/D");
    expect_near(p.points[3].incr, 0.2 * ns);
    EXPECT_EQ(p.points[3].incr_spread, before.points[3].incr_spread);
    f.undo();
    EXPECT_TRUE(f.session.write("override").create_sta_delay_override(
        {.scenario = f.scenario, .kind = le::StaArcKind::CELL, .from = pin("u/A"), .to = pin("u/Z"), .add = true, .value = 0.2 * ns}));
    expect_near(f.path("r2/D").points[3].incr, before.points[3].incr + 0.2 * ns);
    f.undo();
    EXPECT_TRUE(f.session.write("override").create_sta_check_override(
        {.scenario = f.scenario, .check = le::StaLibraryCheck::SETUP, .from = pin("r2/CK"), .to = pin("r2/D"), .value = 0.1 * ns}));
    p = f.path("r2/D");
    expect_near(p.check.value, 0.1 * ns);
    EXPECT_EQ(p.check.value_spread, before.check.value_spread);
}

// Derates scale the mean with its shift, and the deviation with its skewness.
TEST(Statistical, MomentsWithDerates)
{
    Skewed f;
    const TimingPath plain = f.path("r2/D");
    const Spread launch = plain.launch_clock.back().spread;
    const auto with = [&](const char *command)
    {
        f.sdc({command});
        const TimingPath p = f.path("r2/D");
        f.undo();
        return p;
    };
    TimingPath p = with("set_timing_derate -late -data -cell_delay 1.5");
    expect_near(p.points[3].incr, 1.5 * plain.points[3].incr);
    EXPECT_EQ(p.check.arrival_spread, plain.check.arrival_spread);
    p = with("set_timing_derate -late -data -cell_delay -pocvm_coefficient_scale_factor 1.5");
    expect_near(p.points[3].incr, plain.points[3].incr);
    expect_moment(p.check.arrival_spread.third, launch.third + 3.375 * (plain.check.arrival_spread.third - launch.third));
    p = with("set_timing_derate -late -cell_check -pocvm_guardband 2");
    expect_near(p.check.value, 2 * plain.check.value);
    expect_moment(p.check.value_spread.third, 8 * plain.check.value_spread.third);
}

// What is said of a library's moments: that they count, and that some lean further than counts.
TEST(Statistical, MomentsReported)
{
    Skewed f;
    f.slacks();
    // The inverter's, both edges of one arc.
    const auto said = f.engine->messages().take_output();
    const auto says = [&](std::string_view id, std::string_view text)
    { return std::ranges::count_if(said, [&](const std::string &line) { return line.contains(id) && line.contains(text); }); };
    EXPECT_EQ(says("STA-VAR-015", "1 cell arc(s)"), 1);
    EXPECT_EQ(says("STA-VAR-014", "6 cell arc(s)"), 1);
    // Nothing to say of a library without any, nor when they don't count.
    Varied none("tree", tree);
    none.sdc({clk2, propagated});
    none.vary(0.1);
    const std::vector<double> before = none.see();
    none.option("lvf_moments", "false");
    EXPECT_TRUE(none.see() == before);
    Skewed off;
    off.vary(0.1);
    off.option("lvf_moments", "false");
    EXPECT_TRUE(off.see() == before);
    for (Varied *each : {&none, static_cast<Varied *>(&off)})
        EXPECT_EQ(each->reported("STA-VAR-014") + each->reported("STA-VAR-015"), 0u);
}

// Read, change one thing the kept moments depend on, read again; then undo it, redo it and undo it.
TEST(Statistical, MomentsFollowEachDependency)
{
    Varied f("tree", tree, {with_moments(standard_library()), sized_library("plain", "X9", 1), with_moments(sized_library("other", "X8", 1))});
    f.sdc({clk2, propagated, "set_input_transition 0.1 [get_ports {clk d}]"});
    f.vary(0.1);
    const std::vector<double> base = f.see();
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = f.see();
        EXPECT_FALSE(changed == base);
        f.undo();
        EXPECT_TRUE(f.see() == base);
        f.redo();
        EXPECT_TRUE(f.see() == changed);
        f.undo();
        EXPECT_TRUE(f.see() == base);
    };
    follows("lvf_moments", [&] { f.option("lvf_moments", "false"); });
    follows("statistical_timing", [&] { f.option("statistical_timing", "off"); });
    follows("statistical_sigmas", [&] { f.option("statistical_sigmas", "2"); });
    follows("a slew", [&] { f.sdc({"set_input_transition 0.3 [get_ports clk]"}); });
    follows("a load", [&] { f.sdc({"set_load 0.05 [get_nets b]"}); });
    follows("a scale of the deviation", [&] { f.sdc({"set_timing_derate -late -pocvm_coefficient_scale_factor 1.1 [get_cells u]"}); });
    follows("a cell without tables of its variation", [&] { f.swap("u", "INV_X9"); });
    follows("the shared part", [&] { f.option("shared_clock_credit", "false"); });
    // The same delays and moments under another name: nothing but the name changes.
    f.swap("u", "INV_X8");
    EXPECT_TRUE(f.see() == base);
    f.undo();
    EXPECT_TRUE(f.see() == base);
}

// With moments a pulse is as narrow, and a net switches as early and late, as the skewed times say.
TEST(Statistical, MomentsOfPulsesAndWindows)
{
    Skewed f;
    f.sdc({"set_min_pulse_width 0.1 [get_clocks clk]"});
    f.option("shared_clock_credit", "false");
    const Slacks &s = f.slacks();
    le::ext::ReadView view = f.session.read();
    const auto a = s.arrivals().clocks_ptr();
    const VertexId v = a->network().graph().vertex(f.netlist->find_pin("r1/CK"), true);
    const int point = a->network().point(0, v);
    const Spread both = a->spread(0, point, late, rise, rise) + a->spread(0, point, early, fall, fall);
    EXPECT_NE(both.third, 0);
    int found = 0;
    for (const PulseCheck &c : check_pulses(view.root(), s, 0b111, true, nullptr, nullptr).checks)
        if (f.netlist->pin_name(c.pin) == "r1/CK" && c.kind == PulseKind::high)
        {
            ++found;
            expect_near(c.variation, 3 * std::sqrt(both.variance) + 8.0 / 6 * both.third / both.variance);
        }
    EXPECT_EQ(found, 1);
    const auto arrivals = f.engine->arrivals(view, f.scenario);
    ASSERT_TRUE(arrivals);
    const auto window = sta::si::Windows(view.root(), *arrivals, {}).switching(f.netlist->find_net("k1"), rise);
    ASSERT_EQ(window.ranges.size(), 1u);
    const VertexId z = a->network().graph().vertex(f.netlist->find_pin("c1/Z"), true);
    const int at = a->network().point(0, z);
    const auto &range = window.ranges.front();
    const Spread first = a->spread(0, at, early, rise, rise), last = a->spread(0, at, late, rise, rise);
    EXPECT_NE(first.third, 0);
    // Both ends are taken back by the same transition, as the two are alike here.
    expect_near(range.last - range.first, a->raw(0, at, late, rise, rise) - a->raw(0, at, early, rise, rise) + deviation(3, first) + deviation(3, last));
}

// The report's lines add up to the slack, and a cell's calculation to its delay.
TEST(Statistical, MomentsInReports)
{
    Skewed f;
    const std::string text = f.report({"-to", "r2/D", "-digits", "6"});
    const Check c = f.path("r2/D").check;
    const double even = 3 * std::sqrt(c.variance());
    EXPECT_TRUE(text.contains(std::format("{:.6f}   3 standard deviations of {:.6f}", -even / ns, even / 3 / ns))) << text;
    EXPECT_TRUE(text.contains(std::format("{:.6f}   skewness of the variation", (even - c.margin()) / ns))) << text;
    f.option("statistical_sigmas", "1");
    EXPECT_FALSE(f.report({"-to", "r2/D"}).contains("skewness"));
}

// Saved and reopened: the same slacks.
TEST(Statistical, Saved)
{
    const std::string library = with_moments(standard_library());
    Varied f("tree", tree, {library});
    f.sdc({clk2, propagated});
    f.vary_all();
    f.option("statistical_sigmas", "2.5");
    std::vector<double> expected;
    for (const EndpointSlack &e : f.slacks().endpoints())
        expected.push_back(e.slack);
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_statistical_{}.led", getpid());
    ASSERT_TRUE(f.session.write().write_db(path.string()));
    le::Session reopened;
    le::StaScenarioId scenario;
    {
        le::ext::WriteView view = reopened.write("reopen");
        const auto read = view.read_db(path.string());
        std::filesystem::remove(path);
        ASSERT_TRUE(read) << read.error();
        auto builds = liberty::build_files({});
        builds.push_back(liberty::build_text(library, "extra0.lib"));
        ASSERT_TRUE(liberty::load_libraries(view, std::move(builds), {"extra0.lib"}));
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_tree"), "tree"))));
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
