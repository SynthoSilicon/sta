// Glitches on a scenario's nets (STA-123, plan §5.10.4): their height, what each
// receiver bears, what they follow, and sta_glitches.

#include "report/failures.hpp"
#include "report/glitches.hpp"
#include "report/summary.hpp"
#include "results/snapshot.hpp"
#include "rows_fixture.hpp"
#include "si/glitches.hpp"
#include "staged_library.hpp"
#include "upf_lines.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <optional>

using namespace sta;
using namespace sta::test;
using namespace sta::si;

namespace
{
    // The synthetic library with noise data, its cells named `<name>_<size>1` and
    // `<name>_<size>2`; without its noise immunity tables if asked.
    std::string noise_library(const std::string &name, const std::string &size, bool tables)
    {
        std::ifstream in(liberty_data_dir / "sta_tt_0p9v_noise.lib");
        std::string out;
        bool skipped = false;
        for (std::string line; std::getline(in, line);)
        {
            if (line.starts_with("library ("))
                line = "library (" + name + ") {";
            else if (const std::size_t at = line.find("_X"); line.contains(" cell (") && at != std::string::npos)
                line.replace(at, 2, "_" + size);
            skipped = skipped || (!tables && line.contains("noise_immunity_") && line.ends_with("{"));
            if (!skipped)
                out += line + "\n";
            skipped = skipped && line.find_first_not_of(' ') != line.find('}');
        }
        return out;
    }

    constexpr const char *regions[] = {"high_down", "low_up", "high_up", "low_down"}; // by NoiseRegion

    struct Noisy : Rows
    {
        using Rows::Rows;

        std::shared_ptr<const Glitches> glitches(unsigned wanted = 0xf)
        {
            const le::ext::ReadView view = session.read();
            const auto made = engine->glitches(view, scenario, wanted);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            return made.value_or(nullptr);
        }
        static std::string receiver(const Glitches &all, const Glitch &g)
        {
            const auto &graph = all.arrivals().graph();
            return graph.netlist().pin_name(graph.vertices()[graph.edges()[g.edge].to].pin);
        }
        // All of 0 where there is none.
        Glitch glitch(const char *pin, NoiseRegion region)
        {
            const auto all = glitches();
            for (const Glitch &g : all->all())
                if (g.region == region && receiver(*all, g) == pin)
                    return g;
            return {.region = region};
        }
        Result<std::string> report(const std::vector<std::string> &args)
        {
            const le::ext::ReadView view = session.read();
            return report::glitches(*engine, view, args, "now");
        }
        std::string text(const std::vector<std::string> &args)
        {
            const auto made = report(args);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            return made.value_or("");
        }
    };

    // What STA-SI-003 said since the last call.
    std::vector<std::string> warnings(Noisy &f)
    {
        std::vector<std::string> out;
        for (const std::string &line : f.engine->messages().take_output())
            if (line.contains("STA-SI-003"))
                out.push_back(line);
        return out;
    }

    // Two rows more than Rows, w3 and w4 driving h next to v, and a register on v.
    const char *const three_rows = "module trio (a, b, d, clk, ya, yb, yd, q);\n  input a, b, d, clk;\n  output ya, yb, yd, q;\n  wire v, g, h;\n"
                                   "  INV_X1 u1 (.A(a), .Z(v));\n  INV_X1 u2 (.A(v), .Z(ya));\n  DFF_X1 r (.D(v), .CK(clk), .Q(q));\n"
                                   "  INV_X1 w1 (.A(b), .Z(g));\n  INV_X1 w2 (.A(g), .Z(yb));\n"
                                   "  INV_X1 w3 (.A(d), .Z(h));\n  INV_X1 w4 (.A(h), .Z(yd));\nendmodule\n";

    // v beside both g and h.
    struct Three : Clocks
    {
        le::RcCornerId corner;
        Three() : Clocks("trio", three_rows)
        {
            corner = *session.write("corner").create_rc_corner({.name = "typ"});
            const le::NetParasiticsId g = net("g", {"w1/Z", "w2/A"}, {}), h = net("h", {"w3/Z", "w4/A"}, {});
            net("v", {"u1/Z", "u2/A", "r/D"}, {{g, 0.006}, {h, 0.004}});
            sdc({"create_clock -name c -period 10", "create_clock -name k -period 10 [get_ports clk]", "set_input_transition 0.05 [get_ports {a b d}]", "set_input_delay -min 1 -clock c [get_ports {a b d}]", "set_input_delay -max 1.5 -clock c [get_ports {a b d}]"});
        }
        le::NetParasiticsId net(const char *name, const std::vector<const char *> &pins, const std::vector<std::pair<le::NetParasiticsId, double>> &couplings)
        {
            le::ext::WriteView view = session.write("extract");
            le::ext::ParasiticsBuilder rc;
            for (std::size_t i = 0; i < pins.size(); ++i)
            {
                const std::uint32_t node = rc.add_node();
                rc.add_pin(node, netlist->pin_occurrence(netlist->find_pin(pins[i])));
                rc.add_capacitor(node, 0.002 * pf);
                if (i)
                    rc.add_resistor(node - 1, node, 200);
            }
            for (const auto &[other, farads] : couplings)
                rc.add_coupling(1, other, 0, farads * pf);
            const auto made = rc.create(view, corner, netlist->net_occurrence(netlist->find_net(name)), "mock");
            EXPECT_TRUE(made);
            return *made;
        }
    };
}

// Each type in turn, against the closed form of a net without wire resistance.
TEST(Glitches, FourTypes)
{
    Noisy f;
    f.wire("v", "u1/Z", "u2/A", f.neighbour, 6, 0.001);
    const auto all = f.glitches();
    ASSERT_TRUE(all);
    const DelayCalc &d = *all->arrivals().clocks().delays_ptr();
    const VertexId neighbour = d.graph().vertex(f.netlist->find_pin("w1/Z"), true);
    int seen = 0;
    for (const Glitch &g : all->all())
    {
        if (Noisy::receiver(*all, g) != "u2/A")
            continue;
        ++seen;
        const auto detail = all->detail(g);
        ASSERT_TRUE(detail);
        ASSERT_EQ(detail->neighbours.size(), 1u);
        const auto &one = detail->neighbours[0];
        EXPECT_EQ(one.net, f.netlist->find_net("g"));
        EXPECT_NEAR(one.farads, 0.006 * pf, 1e-24);
        // Up from a rising neighbour, down from a falling one.
        const int rf = g.region == NoiseRegion::above_low || g.region == NoiseRegion::above_high ? rise : fall;
        EXPECT_EQ(one.ramp, d.slew(neighbour, early, rf));
        const LumpedPulse expected = lumped_pulse(detail->holding.ohms, 0.006 * pf, 0.006 * pf + inv_cap, one.ramp);
        EXPECT_NEAR(g.height, 0.9 * expected.peak, 0.9 * expected.peak * 0.01) << regions[static_cast<int>(g.region)];
        EXPECT_NEAR(g.width, expected.width, expected.width * 0.03);
        EXPECT_EQ(one.adds, g.height);
        EXPECT_EQ(one.height, g.height);
        // No noise data: 0.3 of the supply.
        EXPECT_EQ(g.from, GlitchLimit::option);
        EXPECT_NEAR(g.limit, 0.27, 1e-12);
    }
    EXPECT_EQ(seen, 4);
    // Only those asked for.
    const auto up = f.glitches(1u << static_cast<int>(NoiseRegion::above_low));
    ASSERT_FALSE(up->all().empty());
    for (const Glitch &g : up->all())
        EXPECT_EQ(g.region, NoiseRegion::above_low);
}

// A net has none where its driver, or the receiver, is off in the mode's power state.
TEST(Glitches, NoneWhereSuppliesAreOff)
{
    Noisy f;
    f.wire("v", "u1/Z", "u2/A", f.neighbour, 6, 0.001);
    const auto seen = [&] { return f.glitch("u2/A", NoiseRegion::above_low).height > 0; };
    ASSERT_TRUE(seen());
    upf_lines(f, {"create_power_domain TOP -include_scope", "create_power_domain A -elements {u1}", "create_power_domain B -elements {u2}",
                  "add_power_state -supply A.primary -state {OFF -supply_expr {power == OFF}}", "add_power_state -supply B.primary -state {OFF -supply_expr {power == OFF}}",
                  "add_power_state -supply TOP.primary -state {ON -supply_expr {power == {FULL_ON 0.9}}}"});
    for (const char *state : {"A.primary.OFF", "B.primary.OFF"})
    {
        ASSERT_TRUE(f.session.write("state").update_sta_mode(f.mode, {.power_state = state}));
        EXPECT_FALSE(seen()) << state;
    }
    ASSERT_TRUE(f.session.write("state").update_sta_mode(f.mode, {.power_state = "TOP.primary.ON"}));
    EXPECT_TRUE(seen());
}

// The receiver's tables, else its curve, else the option.
TEST(Glitches, Limits)
{
    Noisy f(true, {noise_library("tables", "N", true), noise_library("curves", "C", false)});
    f.wire("v", "u1/Z", "u2/A", f.neighbour, 60);
    f.sdc({"set_load 0.02 [get_ports ya]"});
    const auto clamped = [](double width) { return std::clamp(width / ns, 0.05, 1.0); };
    f.swap("u2", "INV_N1");
    const struct
    {
        NoiseRegion region;
        double a, b, c;
    } tables[] = {{NoiseRegion::below_high, 0.5, -0.1, 1}, {NoiseRegion::above_low, 0.45, -0.1, 1}, {NoiseRegion::above_high, 0.3, -0.05, 0.5}, {NoiseRegion::below_low, 0.28, -0.05, 0.5}};
    for (const auto &t : tables)
    {
        const Glitch g = f.glitch("u2/A", t.region);
        ASSERT_GT(g.height, 0);
        EXPECT_EQ(g.from, GlitchLimit::table);
        EXPECT_NEAR(g.limit, t.a + t.b * clamped(g.width) + t.c * 0.02, 1e-9) << regions[static_cast<int>(t.region)];
    }
    // The first cell has curves for noise between the rails, the second beyond them.
    f.swap("u2", "INV_C1");
    for (const auto &[region, height, area] : {std::tuple(NoiseRegion::below_high, 0.3, 0.09), std::tuple(NoiseRegion::above_low, 0.28, 0.08)})
    {
        const Glitch g = f.glitch("u2/A", region);
        ASSERT_GT(g.width, 0.02 * ns);
        EXPECT_EQ(g.from, GlitchLimit::curve);
        EXPECT_NEAR(g.limit, height + area / (g.width / ns - 0.02), 1e-9);
    }
    EXPECT_EQ(f.glitch("u2/A", NoiseRegion::above_high).from, GlitchLimit::option);
    f.swap("u2", "INV_C2");
    EXPECT_EQ(f.glitch("u2/A", NoiseRegion::above_high).from, GlitchLimit::curve);
    const Glitch plain = f.glitch("u2/A", NoiseRegion::above_low);
    EXPECT_EQ(plain.from, GlitchLimit::option);
    EXPECT_NEAR(plain.limit, 0.27, 1e-12);
    f.option("glitch_min_height", "0.05");
    EXPECT_NEAR(f.glitch("u2/A", NoiseRegion::above_low).limit, 0.045, 1e-12);
    EXPECT_NEAR(f.glitch("u2/A", NoiseRegion::above_low).slack(), 0.045 - plain.height, 1e-12);
}

// A glitch narrower than the curve's width does nothing, however high.
TEST(Glitches, TooNarrowToMatter)
{
    std::string library = noise_library("curves", "C", false);
    const std::string width = "width_coefficient : 0.02;";
    for (std::size_t at; (at = library.find(width)) != std::string::npos;)
        library.replace(at, width.size(), "width_coefficient : 50;");
    Noisy f(true, {library});
    f.swap("u2", "INV_C1");
    const Glitch g = f.glitch("u2/A", NoiseRegion::above_low);
    EXPECT_GT(g.height, 0);
    EXPECT_EQ(g.from, GlitchLimit::curve);
    EXPECT_TRUE(std::isinf(g.limit));
    const auto row = lines(f.text({"-with_passing", "-types", "low_up"}), "u2/A").at(0);
    EXPECT_EQ(row[0], "none");
    EXPECT_EQ(row[2], "none");
}

// A library without noise data: as high as on the same net held by a transistor that saturates,
// followed in small steps, or a little higher.
TEST(Glitches, HeldByATransistor)
{
    Noisy f;
    // The neighbour is a port's net, which switches as fast however much couples to it.
    f.sdc({"set_input_transition 1 [get_ports a]", "set_input_transition 0.01 [get_ports b]"});
    const le::NetParasiticsId fast = f.wire("b", "b", "w1/A", {}, 0);
    // A cell's, and an input port's, which has no supply of its own.
    for (const auto &[net, from, to] : {std::tuple("v", "u1/Z", "u2/A"), std::tuple("a", "a", "u1/A")})
    {
        double most = 0;
        for (const double coupling : {0.5, 2.0, 6.0, 20.0, 60.0})
            for (const NoiseRegion region : {NoiseRegion::above_low, NoiseRegion::below_high, NoiseRegion::above_high, NoiseRegion::below_low})
            {
                SCOPED_TRACE(std::format("{} {} fF {}", net, coupling, regions[static_cast<int>(region)]));
                f.wire(net, from, to, fast, coupling, 0);
                const auto all = f.glitches();
                const auto g = std::ranges::find_if(all->all(), [&](const Glitch &one) { return one.region == region && Noisy::receiver(*all, one) == to; });
                ASSERT_NE(g, all->all().end());
                const auto detail = all->detail(*g);
                ASSERT_TRUE(detail);
                ASSERT_EQ(detail->neighbours.size(), 1u);
                ASSERT_EQ(detail->holding.source, HoldingSource::transition);
                const auto &n = detail->neighbours[0];
                const delaycalc::DelayCalc &delays = *all->arrivals().clocks().delays_ptr();
                const int rf = region == NoiseRegion::below_high || region == NoiseRegion::above_high ? delaycalc::rise : delaycalc::fall;
                const double farads = delays.load(all->arrivals().graph().edges()[g->edge].from, detail->mm, rf), ohms = detail->holding.at(0).ohms, supply = 0.9;
                // At the rail its current grows by V / ohms, and is highest from half the supply on.
                const bool beyond = region == NoiseRegion::above_high || region == NoiseRegion::below_low;
                double highest = 0, volts = 0;
                const double dt = n.ramp / 20000;
                for (double t = 0; t < 1.2 * n.ramp; t += dt)
                {
                    const double x = std::min(volts / supply / 0.5, 1.0);
                    const double amperes = beyond ? volts / ohms : supply * 0.5 / ohms * x * (1 - x / 2);
                    volts += (t < n.ramp ? n.farads * n.swing / n.ramp : 0) * dt / farads - amperes * dt / farads;
                    highest = std::max(highest, volts);
                }
                EXPECT_GT(g->height, 0.99 * highest);
                EXPECT_LT(g->height, 1.25 * highest) << highest;
                most = std::max(most, highest);
            }
        EXPECT_GT(most, 0.3) << net;
    }
}

// Neighbours whose windows overlap add up, others don't: the higher one counts.
TEST(Glitches, NeighboursTogether)
{
    struct Trio : Three
    {
        // What g and h add to v's low_up at u2/A, and do alone.
        struct Parts
        {
            double height, adds[2], alone[2];
        };
        Parts parts()
        {
            const le::ext::ReadView view = session.read();
            const auto all = engine->glitches(view, scenario);
            EXPECT_TRUE(all);
            // What a report shows is what was found, at each of several loads.
            for (const Glitch &g : (*all)->all())
            {
                double sum = 0;
                const auto detail = (*all)->detail(g);
                EXPECT_TRUE(detail);
                for (const auto &n : detail->neighbours)
                    sum += n.adds;
                EXPECT_NEAR(sum, g.height, g.height * 1e-9);
            }
            Parts out{};
            for (const Glitch &g : (*all)->all())
                if (g.region == NoiseRegion::above_low && Noisy::receiver(**all, g) == "u2/A")
                {
                    out.height = g.height;
                    const auto detail = (*all)->detail(g);
                    for (const auto &n : detail->neighbours)
                    {
                        const int i = (*all)->arrivals().graph().netlist().nets()[n.net].name == "g" ? 0 : 1;
                        out.adds[i] = n.adds;
                        out.alone[i] = n.height;
                    }
                }
            return out;
        }
    } f;
    const Trio::Parts together = f.parts();
    ASSERT_GT(together.alone[1], 0);
    EXPECT_GT(together.alone[0], together.alone[1]);
    EXPECT_NEAR(together.height, together.alone[0] + together.alone[1], together.height * 1e-9);
    f.sdc({"set_input_delay 4 -clock c [get_ports d]"});
    const Trio::Parts apart = f.parts();
    EXPECT_NEAR(apart.height, apart.alone[0], apart.height * 1e-9);
    EXPECT_EQ(apart.adds[1], 0);
    // Unless they switch at any time.
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(model::set_option(view, "crosstalk_any_time", "1"));
    }
    EXPECT_NEAR(f.parts().height, together.height, together.height * 1e-9);
    // Clocks that are never both there, even so; logically exclusive ones are.
    f.sdc({"create_clock -name e -period 7", "set_input_delay 1 -clock e [get_ports d]", "set_clock_groups -logically_exclusive -group {c k} -group e"});
    EXPECT_NEAR(f.parts().height, together.height, together.height * 1e-9);
    f.sdc({"set_clock_groups -physically_exclusive -group {c k} -group e"});
    EXPECT_NEAR(f.parts().height, apart.height, apart.height * 1e-9);

    // What a register stores, and what only passes an inverter.
    const auto report = [&](const std::vector<std::string> &args)
    {
        const le::ext::ReadView view = f.session.read();
        return report::glitches(*f.engine, view, args, "now").value();
    };
    EXPECT_NE(report({"-with_passing"}).find("u2/A"), std::string::npos);
    EXPECT_NE(report({"-with_passing"}).find("r/D"), std::string::npos);
    EXPECT_EQ(report({"-with_passing", "-endpoints"}).find("u2/A"), std::string::npos);
    EXPECT_NE(report({"-with_passing", "-endpoints"}).find("r/D"), std::string::npos);
}

// The net itself needn't switch, or when it does; a constant one has the
// glitches of its level.
TEST(Glitches, HeldNet)
{
    Noisy f;
    const Glitch before = f.glitch("u2/A", NoiseRegion::above_low);
    ASSERT_GT(before.height, 0);
    f.at(5, 1);
    EXPECT_EQ(f.glitch("u2/A", NoiseRegion::above_low).height, before.height);
    f.sdc({"set_case_analysis 0 [get_ports a]"}); // v is 1
    EXPECT_EQ(f.glitch("u2/A", NoiseRegion::above_low).height, 0);
    EXPECT_EQ(f.glitch("u2/A", NoiseRegion::below_low).height, 0);
    EXPECT_GT(f.glitch("u2/A", NoiseRegion::below_high).height, 0);
    EXPECT_GT(f.glitch("u2/A", NoiseRegion::above_high).height, 0);
    // Nothing from a neighbour that never switches.
    f.sdc({"set_case_analysis 0 [get_ports b]"});
    EXPECT_TRUE(f.glitches()->all().empty());
}

// An estimate's coupling, to neighbours nobody knows: none in the glitches, and
// capacitance to ground on a net that has known ones too.
TEST(Glitches, KnownNeighboursOnly)
{
    const auto counts = [](Noisy &f)
    {
        const le::ext::ReadView view = f.session.read();
        const auto made = f.engine->coupled_nets(view, f.scenario);
        EXPECT_TRUE(made);
        return made.value_or(CoupledNets{});
    };
    Noisy f(false);
    const std::size_t nets = f.netlist->nets().size();
    EXPECT_EQ(counts(f), (CoupledNets{.nets = nets, .coupled = 0, .estimated = 1}));
    EXPECT_TRUE(f.glitches()->all().empty());
    warnings(f);
    EXPECT_EQ(f.text({"-with_passing"}), "");
    const std::vector<std::string> said = warnings(f);
    ASSERT_EQ(said.size(), 1u);
    EXPECT_TRUE(said[0].contains(std::format("no net of {} has a coupling capacitance to another net (1 only an estimate's", nets))) << said[0];

    // The same options as ever are refused, couplings or not.
    EXPECT_EQ(f.report({"-types", "up"}).error().id, "STA-RPT-001");

    // One known neighbour: both nets have a coupling, and the estimate's is only a load.
    const le::NetParasiticsId g = f.wire("g", "w1/Z", "w2/A", {}, 0);
    f.wire("v", "u1/Z", "u2/A", g, 6, 0.001, 4);
    EXPECT_EQ(counts(f), (CoupledNets{.nets = nets, .coupled = 2, .estimated = 0}));
    const auto all = f.glitches();
    bool seen = false;
    for (const Glitch &one : all->all())
        if (Noisy::receiver(*all, one) == "u2/A")
        {
            const auto detail = all->detail(one);
            ASSERT_TRUE(detail);
            ASSERT_EQ(detail->neighbours.size(), 1u);
            EXPECT_EQ(detail->neighbours[0].net, f.netlist->find_net("g"));
            const LumpedPulse expected = lumped_pulse(detail->holding.ohms, 0.006 * pf, 0.010 * pf + inv_cap, detail->neighbours[0].ramp);
            EXPECT_NEAR(one.height, 0.9 * expected.peak, 0.9 * expected.peak * 0.01);
            seen = true;
        }
    EXPECT_TRUE(seen);
    EXPECT_TRUE(f.text({}).contains(std::format("\nNets with coupling capacitances: 2 of {}\n\n", nets))) << f.text({});
    // A net with only an estimate's beside them.
    f.wire("a", "a", "u1/A", {}, 6);
    EXPECT_EQ(counts(f), (CoupledNets{.nets = nets, .coupled = 2, .estimated = 1}));
    EXPECT_TRUE(f.text({}).contains(std::format("Nets with coupling capacitances: 2 of {} (1 more only an estimate's, not used)\n", nets)));
    // Scaled to nothing at the RC corner.
    ASSERT_TRUE(f.session.write("scale").update_rc_corner(f.corner, {.coupling_scale = 0}));
    EXPECT_EQ(counts(f).coupled, 0u);
    EXPECT_EQ(f.text({}), "");
}

// Scenarios whose RC corners differ: one without couplings is left out, with a warning.
TEST(Glitches, CouplingsPerScenario)
{
    Noisy f;
    const std::size_t nets = f.netlist->nets().size();
    {
        le::ext::WriteView view = f.session.write("second");
        const le::StaScenarioData first = *view.root().get_sta_scenario(f.scenario);
        const auto more = view.create_rc_corner({.name = "more"});
        ASSERT_TRUE(more);
        ASSERT_TRUE(view.update_sta_corner(first.corner, {.rc_corner = "typ"}));
        le::StaCornerData corner = *view.root().get_sta_corner(first.corner);
        corner.name = "other";
        corner.rc_corner = "more";
        const auto made = view.create_sta_corner(corner);
        ASSERT_TRUE(made);
        const auto scenario = view.create_sta_scenario({.name = "second", .mode = first.mode, .corner = *made, .active = true});
        ASSERT_TRUE(scenario);
        f.corner = *more;
    }
    warnings(f);
    const std::string one = f.text({"-with_passing"});
    EXPECT_TRUE(one.contains(std::format("Nets with coupling capacitances: 2 of {}\n", nets))) << one;
    EXPECT_TRUE(one.contains("u2/A"));
    EXPECT_FALSE(one.contains("second"));
    const std::vector<std::string> said = warnings(f);
    ASSERT_EQ(said.size(), 1u);
    EXPECT_TRUE(said[0].contains("scenario second: no net")) << said[0];
    // Every net coupled in the second: two counts.
    const le::NetParasiticsId g = f.wire("g", "w1/Z", "w2/A", {}, 0);
    const le::NetParasiticsId a = f.wire("a", "a", "u1/A", g, 5);
    f.wire("v", "u1/Z", "u2/A", a, 6);
    const std::string both = f.text({"-with_passing"});
    EXPECT_TRUE(both.contains(std::format("Nets with coupling capacitances: 2 of {0} in default; 3 of {0} in second\n", nets))) << both;
}

// sta_failures and sta_summary have them only where they are worked out unasked.
TEST(Glitches, AmongFailures)
{
    Noisy f;
    f.wire("v", "u1/Z", "u2/A", f.neighbour, 6, 0.001);
    const auto text = [&](auto &report)
    {
        const le::ext::ReadView view = f.session.read();
        const auto made = report(*f.engine, view, std::vector<std::string>{}, "now");
        EXPECT_TRUE(made) << (made ? "" : made.error().text);
        return made.value_or("");
    };
    EXPECT_FALSE(text(report::failures).contains("glitch"));
    EXPECT_TRUE(text(report::summary).contains("  -         default\n")) << text(report::summary);
    ASSERT_TRUE(f.session.write("on").update_sta_scenario(f.scenario, {.noise = true}));
    f.option("glitch_min_height", "0.01");
    const std::string failures = text(report::failures);
    EXPECT_TRUE(failures.contains("V     low_up glitch\n")) << failures;
    EXPECT_TRUE(failures.contains("\nGlitches: ")) << failures;
    EXPECT_FALSE(text(report::summary).contains("  -         default\n")) << text(report::summary);
}

// Early and late analysis see other loads: the worse counts.
TEST(Glitches, EarlyAndLate)
{
    Noisy f;
    const auto height = [&] { return f.glitch("u2/A", NoiseRegion::above_low).height; };
    const double plain = height();
    {
        // Another RC corner for hold, with twice the coupling.
        le::ext::WriteView view = f.session.write("corner");
        const auto more = view.create_rc_corner({.name = "more"});
        ASSERT_TRUE(more);
        const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
        ASSERT_TRUE(view.update_sta_corner(corner, {.rc_corner_early = "more", .rc_corner_late = "typ"}));
    }
    const le::RcCornerId typ = f.corner;
    f.corner = f.session.read().root().get_rc_corner_by_name("more");
    const le::NetParasiticsId other = f.wire("g", "w1/Z", "w2/A", {}, 0);
    f.wire("v", "u1/Z", "u2/A", other, 12);
    EXPECT_GT(height(), plain * 1.2);
    f.wire("v", "u1/Z", "u2/A", other, 3);
    // The late one is worse now, and as it was: the neighbour is slower in the
    // early corner, but as fast as before in this one.
    EXPECT_NEAR(height(), plain, plain * 1e-9);
    f.corner = typ;
    const auto all = f.glitches();
    for (const Glitch &g : all->all())
    {
        const auto detail = all->detail(g);
        ASSERT_TRUE(detail);
        ASSERT_EQ(detail->neighbours.size(), 1u);
        EXPECT_EQ(detail->neighbours[0].adds, g.height);
    }
}

// Not known how strongly it is held: said, and not taken for silence.
TEST(Glitches, Unheld)
{
    Noisy f;
    f.wire("a", "a", "u1/A", f.neighbour, 6);
    EXPECT_GT(f.glitch("u1/A", NoiseRegion::above_low).height, 0);
    EXPECT_TRUE(f.glitches()->unheld().empty());
    EXPECT_EQ(f.text({}).find("Not checked"), std::string::npos);
    f.sdc({"set_input_transition 0 [get_ports a]"});
    EXPECT_EQ(f.glitches()->unheld(), std::vector{f.netlist->find_net("a")});
    EXPECT_NE(f.text({}).find("Not checked: 1 net, such as a, whose driver doesn't say how strongly it holds it."), std::string::npos) << f.text({});
    // Only for the types asked for, though glitches that are followed need another.
    f.sdc({"set_input_transition -fall 0.02 [get_ports a]"});
    EXPECT_EQ(f.text({"-types", "low_up"}).find("Not checked"), std::string::npos);
    EXPECT_NE(f.text({"-types", "high_down"}).find("Not checked"), std::string::npos);
}

TEST(Glitches, NotOnIdealOrGivenNets)
{
    Noisy f;
    ASSERT_GT(f.glitch("u2/A", NoiseRegion::above_low).height, 0);
    f.sdc({"set_load 0.01 [get_nets v]"});
    EXPECT_EQ(f.glitch("u2/A", NoiseRegion::above_low).height, 0);
    ASSERT_TRUE(f.session.write().undo());
    f.sdc({"set_ideal_network -no_propagate [get_nets v]"});
    EXPECT_EQ(f.glitch("u2/A", NoiseRegion::above_low).height, 0);
}

// Each thing the result depends on: read, changed alone, read again, and as a new
// engine has it; then undone.
TEST(Glitches, FollowsEachDependency)
{
    std::string high = sized_library("high", "X5", 1);
    const std::string supply = "voltage_map (VDD, 0.9)";
    ASSERT_TRUE(high.contains(supply));
    high.replace(high.find(supply), supply.size(), "voltage_map (VDD, 1.2)");
    Noisy f(true, {sized_library("strong", "X4", 0.6), high, noise_library("tables", "N", true)});
    f.wire("v", "u1/Z", "u2/A", f.neighbour, 6, 400, 2);
    const auto see = [&]
    {
        const auto numbers = [](const Glitches *all)
        {
            std::vector<double> out;
            for (const Glitch &g : all ? all->all() : std::vector<Glitch>())
                if (Noisy::receiver(*all, g) == "u2/A")
                    out.insert(out.end(), {static_cast<double>(g.region), g.height, g.width, g.limit});
            return out;
        };
        const std::vector<double> out = numbers(f.glitches().get());
        const le::ext::ReadView view = f.session.read();
        sta::Engine fresh(f.ctx.other("liberty").value());
        const auto expected = fresh.glitches(view, f.scenario);
        EXPECT_TRUE(expected);
        EXPECT_EQ(out, numbers(expected->get()));
        return out;
    };
    const std::vector<double> base = see();
    ASSERT_EQ(base.size(), 16u);
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = see();
        EXPECT_NE(changed, base);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(see(), base);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_EQ(see(), changed);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(see(), base);
    };
    const auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    const auto option = [&](const char *name, const char *value) { return [&f, name, value] { f.option(name, value); }; };
    follows("the net's RC", [&] { f.wire("v", "u1/Z", "u2/A", f.neighbour, 6, 700, 2); });
    follows("its coupling", [&] { f.wire("v", "u1/Z", "u2/A", f.neighbour, 9, 400, 2); });
    follows("the RC corner's scales",
            [&]
            {
                le::ext::WriteView view = f.session.write("scale");
                ASSERT_TRUE(view.update_rc_corner(f.corner, {.coupling_scale = 1.5}));
            });
    follows("the neighbour's transition", sdc("set_load 0.03 [get_nets g]"));
    follows("the neighbour's driver", [&] { f.swap("w1", "INV_X4"); });
    follows("the neighbour's supply", [&] { f.swap("w1", "INV_X5"); });
    follows("a constant neighbour", sdc("set_case_analysis 0 [get_ports b]"));
    follows("a constant net", sdc("set_case_analysis 0 [get_ports a]"));
    follows("the net's driver", [&] { f.swap("u1", "INV_X4"); });
    follows("its receiver's load on the net", [&] { f.swap("u2", "INV_X4"); });
    follows("its receiver's limit", [&] { f.swap("u2", "INV_N1"); });
    follows("its receiver's supply", [&] { f.swap("u2", "INV_X5"); });
    follows("an exclusion",
            [&]
            {
                const auto net = [&](const char *name) { return std::vector{f.netlist->net_occurrence(f.netlist->find_net(name))}; };
                ASSERT_TRUE(f.session.write("exclusion").create_sta_crosstalk_ignore({.scenario = f.scenario, .nets = net("v"), .neighbours = net("g")}));
            });
    follows("glitch_min_height", option("glitch_min_height", "0.2"));
    follows("crosstalk_min_share", option("crosstalk_min_share", "0.6"));
    // What the receiver drives is in its tables' limits.
    f.swap("u2", "INV_N1");
    const std::vector<double> loaded = see();
    f.sdc({"set_load 0.05 [get_ports ya]"});
    EXPECT_NE(see(), loaded);
}

TEST(Glitches, Report)
{
    Noisy f;
    // All pass until the limit is under them.
    const std::string fine = f.text({});
    EXPECT_NE(fine.find("Summary: receivers with a glitch"), std::string::npos) << fine;
    EXPECT_EQ(fine.find("u2/A"), std::string::npos) << fine;
    f.option("glitch_min_height", "0.0001");
    const std::string text = f.text({"-digits", "9", "-neighbours"});
    EXPECT_NE(text.find("Glitches: 2 receivers fail\n"), std::string::npos) << text;
    const auto row = lines(text, " u2/A").at(0);
    // The type with the least slack.
    Glitch worst{.height = 0, .limit = 1};
    for (const NoiseRegion region : noise_regions)
        if (const Glitch g = f.glitch("u2/A", region); g.slack() < worst.slack())
            worst = g;
    ASSERT_GE(row.size(), 10u) << text;
    EXPECT_NEAR(std::stod(row[0]), worst.slack(), 1e-9);
    EXPECT_NEAR(std::stod(row[1]), worst.height, 1e-9);
    EXPECT_NEAR(std::stod(row[2]), worst.limit, 1e-9);
    EXPECT_NEAR(std::stod(row[3]) * ns, worst.width, 1e-18);
    EXPECT_EQ((std::vector(row.begin() + 4, row.end())), (std::vector<std::string>{regions[static_cast<int>(worst.region)], "glitch_min_height", "1", "v", "u2/A", "g"}));
    // Every type has it in the summary, once.
    for (const char *type : regions)
    {
        const auto line = lines(text, type).at(0);
        EXPECT_EQ((std::vector(line.begin(), line.begin() + 2)), (std::vector<std::string>{"2", "2"})) << text;
    }
    EXPECT_NE(text.find("u2/A: held through "), std::string::npos) << text;
    EXPECT_NE(text.find("from its transition times"), std::string::npos) << text;
    const std::string one = f.text({"-types", "high_up"});
    EXPECT_EQ(one.find("low_up"), std::string::npos);
    EXPECT_NE(one.find("high_up"), std::string::npos);
    EXPECT_EQ(f.text({"-count", "0"}).find("u2/A"), std::string::npos);
    f.wire("g", "w1/Z", "w2/A", f.neighbour, 6);
    for (const auto &[args, id] : std::vector<std::pair<std::vector<std::string>, std::string>>{{{"-types", "up"}, "STA-RPT-001"}, {{"-types", ""}, "STA-RPT-001"}, {{"-count", "-1"}, "STA-RPT-001"}})
        EXPECT_EQ(f.report(args).error().id, id);
}

// A receiver once, with the scenario where it is worst.
TEST(Glitches, SeveralScenarios)
{
    Noisy f;
    f.option("glitch_min_height", "0.0001");
    {
        le::ext::WriteView view = f.session.write("scenarios");
        const le::StaScenarioData first = *view.root().get_sta_scenario(f.scenario);
        ASSERT_TRUE(view.create_sta_scenario({.name = "second", .mode = first.mode, .corner = first.corner, .active = true}));
        // Only this one leaves the neighbour of v out.
        const auto net = [&](const char *name) { return std::vector{f.netlist->net_occurrence(f.netlist->find_net(name))}; };
        ASSERT_TRUE(view.create_sta_crosstalk_ignore({.scenario = f.scenario, .nets = net("v"), .neighbours = net("g")}));
    }
    const std::string text = f.text({});
    const auto rows = lines(text, " u2/A");
    ASSERT_EQ(rows.size(), 1u) << text;
    EXPECT_NE(std::ranges::find(rows[0], "second"), rows[0].end()) << text;
    EXPECT_TRUE(lines(f.text({"-scenarios", "default"}), " u2/A").empty());
}

namespace
{
    struct Stored
    {
        le::StaGlitchData glitch;
        std::vector<le::StaNeighbourData> neighbours;
    };
    le::StaSnapshotId update(Clocks &f, const std::vector<std::string> &args = {})
    {
        const auto made = results::run(f.ctx, *f.engine, args);
        EXPECT_TRUE(made) << (made ? "" : made.error().text);
        return made.value_or(le::StaSnapshotId{});
    }
    std::vector<Stored> stored(Clocks &f, le::StaSnapshotId id)
    {
        const le::ext::ReadView view = f.session.read();
        std::vector<Stored> out;
        for (const le::StaGlitchId g : view.root().get_sta_snapshot_glitches(id))
        {
            out.push_back({*view.root().get_sta_glitch(g), {}});
            for (const le::StaNeighbourId n : view.root().get_sta_glitch_neighbours(g))
                out.back().neighbours.push_back(*view.root().get_sta_neighbour(n));
        }
        return out;
    }
    std::vector<le::StaScenarioId> glitch_scenarios(Clocks &f, le::StaSnapshotId id) { return f.session.read().root().get_sta_snapshot(id)->glitch_scenarios; }
}

// sta_run stores each failing receiver's glitches of each type, as worked out now.
TEST(StoredGlitches, AreTheFailingOnes)
{
    Three f;
    const auto option = [&](const char *name, const std::string &value)
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(model::set_option(view, name, value));
    };
    const auto glitches = [&]
    {
        const le::ext::ReadView view = f.session.read();
        const auto made = f.engine->glitches(view, f.scenario);
        EXPECT_TRUE(made);
        return made.value_or(nullptr);
    };
    // Off by default.
    le::StaSnapshotId id = update(f);
    EXPECT_TRUE(stored(f, id).empty());
    EXPECT_TRUE(glitch_scenarios(f, id).empty());
    option("glitches", "true");
    id = update(f);
    EXPECT_TRUE(stored(f, id).empty()); // all pass
    EXPECT_EQ(glitch_scenarios(f, id), std::vector{f.scenario});

    // A limit that some pass and some don't.
    const auto live = glitches();
    std::vector<double> heights;
    for (const Glitch &g : live->all())
        heights.push_back(g.height);
    std::ranges::sort(heights);
    ASSERT_GE(heights.size(), 8u);
    const double limit = (heights[heights.size() / 2 - 1] + heights[heights.size() / 2]) / 2;
    option("glitch_min_height", std::format("{}", limit / 0.9));
    id = update(f, {"-no_paths"});
    const std::vector<Stored> all = stored(f, id);
    const auto now = glitches();
    std::size_t failing = 0;
    for (const Glitch &g : now->all())
    {
        if (!(g.slack() < 0))
            continue;
        ++failing;
        const std::string receiver = Noisy::receiver(*now, g);
        static constexpr le::StaGlitchType types[] = {le::StaGlitchType::HIGH_DOWN, le::StaGlitchType::LOW_UP, le::StaGlitchType::HIGH_UP, le::StaGlitchType::LOW_DOWN}; // by NoiseRegion
        const auto same = std::ranges::find_if(all, [&](const Stored &s) { return s.glitch.receiver == receiver && s.glitch.type == types[static_cast<int>(g.region)]; });
        ASSERT_NE(same, all.end()) << receiver;
        const le::StaGlitchData &d = same->glitch;
        EXPECT_EQ(d.scenario, std::optional(f.scenario));
        EXPECT_EQ(d.slack, g.slack());
        EXPECT_EQ(d.height, g.height);
        EXPECT_EQ(d.limit, g.limit);
        EXPECT_EQ(d.width, g.width);
        EXPECT_EQ(d.limit_from, le::StaGlitchLimit::GLITCH_MIN_HEIGHT);
        const auto pin = f.netlist->find_pin(receiver);
        EXPECT_EQ(f.netlist->pin(d.receiver_pin), pin);
        EXPECT_FALSE(d.receiver_port.valid());
        EXPECT_EQ(f.netlist->net(d.net), f.netlist->pins()[pin].net);
        EXPECT_EQ(d.net_name, f.netlist->nets()[f.netlist->pins()[pin].net].name);
        const auto detail = now->detail(g);
        ASSERT_TRUE(detail);
        EXPECT_EQ(d.holding_resistance, detail->holding.ohms);
        ASSERT_EQ(same->neighbours.size(), detail->neighbours.size());
        double before = std::numeric_limits<double>::infinity();
        for (const le::StaNeighbourData &n : same->neighbours)
        {
            const auto from = std::ranges::find(detail->neighbours, f.netlist->net(n.net), &GlitchDetail::Neighbour::net);
            ASSERT_NE(from, detail->neighbours.end());
            EXPECT_EQ(n.net_name, f.netlist->nets()[from->net].name);
            EXPECT_EQ(n.adds, from->adds);
            EXPECT_EQ(n.alone, from->height);
            EXPECT_EQ(n.coupling, from->farads);
            EXPECT_LE(n.adds, before);
            before = n.adds;
        }
    }
    EXPECT_EQ(all.size(), failing);
    EXPECT_GT(failing, 0u);
    EXPECT_LT(failing, now->all().size());
    EXPECT_TRUE(std::ranges::is_sorted(all, {}, [](const Stored &s) { return s.glitch.slack; }));
}

// Glitch analysis is on by the option for all scenarios, or by one's own field.
TEST(StoredGlitches, PerScenario)
{
    Noisy f;
    f.option("glitch_min_height", "0.001");
    le::StaScenarioId second;
    {
        le::ext::WriteView view = f.session.write("second");
        const le::StaScenarioData first = *view.root().get_sta_scenario(f.scenario);
        second = *view.create_sta_scenario({.name = "second", .mode = first.mode, .corner = first.corner, .noise = true, .active = true});
    }
    le::StaSnapshotId id = update(f);
    EXPECT_EQ(glitch_scenarios(f, id), std::vector{second});
    std::vector<Stored> all = stored(f, id);
    ASSERT_EQ(all.size(), 8u); // each type at u2/A and at w2/A
    for (const Stored &s : all)
        EXPECT_EQ(s.glitch.scenario, std::optional(second));
    f.option("glitches", "true");
    id = update(f);
    EXPECT_EQ(glitch_scenarios(f, id), (std::vector{f.scenario, second}));
    all = stored(f, id);
    ASSERT_EQ(all.size(), 16u);
    EXPECT_EQ(all.front().glitch.scenario, std::optional(f.scenario));
    EXPECT_EQ(all.back().glitch.scenario, std::optional(second));
    EXPECT_EQ(glitch_scenarios(f, update(f, {"-scenarios", "second"})), std::vector{second});
}

TEST(StoredGlitches, NoneWithoutCouplings)
{
    Noisy f(false);
    f.option("glitches", "true");
    f.option("glitch_min_height", "0.001");
    warnings(f);
    const le::StaSnapshotId id = update(f);
    EXPECT_EQ(warnings(f).size(), 1u);
    EXPECT_TRUE(stored(f, id).empty());
    EXPECT_TRUE(glitch_scenarios(f, id).empty());
}

// A record: stale after a change of what the glitches come from, gone with its snapshot,
// not touched by undo, and readable when its nets are gone.
TEST(StoredGlitches, LiveWithTheirSnapshot)
{
    const struct
    {
        const char *what;
        std::function<void(Noisy &)> make;
    } changes[] = {
        {"its RC", [](Noisy &f) { f.wire("v", "u1/Z", "u2/A", f.neighbour, 9); }},
        {"the RC corner", [](Noisy &f) { ASSERT_TRUE(f.session.write("scale").update_rc_corner(f.corner, {.coupling_scale = 1.5})); }},
        {"glitch_min_height", [](Noisy &f) { f.option("glitch_min_height", "0.002"); }},
        {"follow_glitches", [](Noisy &f) { f.option("follow_glitches", "false"); }},
        {"glitches", [](Noisy &f) { f.option("glitches", "false"); }},
        {"a cell", [](Noisy &f) { f.swap("w1", "INV_X4"); }},
        {"a constraint", [](Noisy &f) { f.sdc({"set_input_delay 2 -clock c [get_ports b]"}); }},
        {"an exclusion",
         [](Noisy &f)
         {
             const auto net = [&](const char *name) { return std::vector{f.netlist->net_occurrence(f.netlist->find_net(name))}; };
             ASSERT_TRUE(f.session.write("exclusion").create_sta_crosstalk_ignore({.scenario = f.scenario, .nets = net("v"), .neighbours = net("g")}));
         }},
    };
    for (const auto &c : changes)
    {
        SCOPED_TRACE(c.what);
        Noisy f(true, {sized_library("strong", "X4", 0.6)});
        f.option("glitches", "true");
        f.option("glitch_min_height", "0.001");
        const le::StaSnapshotId id = update(f, {"-keep"});
        const auto stale = [&]
        {
            const le::ext::ReadView view = f.session.read();
            return results::stale(*f.engine, view, *view.root().get_sta_snapshot(id));
        };
        const std::vector<Stored> before = stored(f, id);
        ASSERT_EQ(before.size(), 8u);
        EXPECT_FALSE(stale());
        c.make(f);
        EXPECT_TRUE(stale());
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_TRUE(stale());
        const std::vector<Stored> after = stored(f, id);
        ASSERT_EQ(after.size(), before.size());
        EXPECT_EQ(after[0].glitch.height, before[0].glitch.height);
        // What a fresh one has is as before the change.
        const std::vector<Stored> again = stored(f, update(f));
        ASSERT_EQ(again.size(), before.size());
        for (std::size_t i = 0; i < again.size(); ++i)
            EXPECT_EQ(again[i].glitch.height, before[i].glitch.height);
    }

    Noisy f;
    f.option("glitches", "true");
    f.option("glitch_min_height", "0.001");
    const auto count = [&]
    {
        const le::ext::ReadView view = f.session.read();
        std::pair<int, int> n;
        view.root().for_each_sta_glitch_id([&](auto) { ++n.first; });
        view.root().for_each_sta_neighbour_id([&](auto) { ++n.second; });
        return n;
    };
    update(f);
    const auto one = count();
    EXPECT_EQ(one, (std::pair{8, 8}));
    le::StaSnapshotId id = update(f);
    EXPECT_EQ(count(), one); // the first went with its glitches
    const auto w1 = f.netlist->occurrence(f.netlist->find_instance("w1")).id;
    ASSERT_TRUE(f.session.write("delete").delete_instance(w1));
    int of_v = 0;
    for (const Stored &s : stored(f, id))
        if (s.glitch.net_name == "v")
        {
            ++of_v;
            EXPECT_EQ(s.neighbours.at(0).net_name, "g");
        }
    EXPECT_EQ(of_v, 4);
    ASSERT_TRUE(f.session.write("delete").delete_sta_snapshot(id));
    EXPECT_EQ(count(), (std::pair{0, 0}));
}

namespace
{
    // a -> u1 -v-> u2 -x-> u3 (a buffer) -z-> u4 -> y, with a register r on z and g beside v.
    const char *const deep = "module deep (a, b, clk, y, yb, q);\n  input a, b, clk;\n  output y, yb, q;\n  wire v, x, z, g;\n"
                             "  INV_X1 u1 (.A(a), .Z(v));\n  INV_X1 u2 (.A(v), .Z(x));\n  BUF_X1 u3 (.A(x), .Z(z));\n  INV_X1 u4 (.A(z), .Z(y));\n"
                             "  DFF_X1 r (.D(z), .CK(clk), .Q(q));\n  INV_X1 w1 (.A(b), .Z(g));\n  INV_X1 w2 (.A(g), .Z(yb));\nendmodule\n";

    struct Deep : Clocks
    {
        le::RcCornerId corner;
        le::NetParasiticsId neighbour;

        // `coupling`: of g to v, in fF.
        explicit Deep(double coupling, const std::vector<std::string> &staged = {"INV_X1", "BUF_X1"}, const std::vector<std::string> &more = {}, const char *verilog = deep, const char *top = "deep")
            : Clocks(top, verilog, texts(staged, more))
        {
            corner = *session.write("corner").create_rc_corner({.name = "typ"});
            // A weak driver beside a strong one: glitches up to most of the supply.
            swap("u1", "INV_SLOW");
            swap("w1", "INV_QUICK");
            neighbour = coupled_wire(*this, corner, "g", "w1/Z", "w2/A", {}, 0);
            couple("v", "u1/Z", "u2/A", coupling);
            sdc({"create_clock -name c -period 10 [get_ports clk]", "set_input_transition 0.02 [get_ports {a b clk}]", "set_input_delay 1 -clock c [get_ports {a b}]"});
            option("glitch_min_height", "0.05");
        }
        static std::vector<std::string> texts(const std::vector<std::string> &staged, std::vector<std::string> more)
        {
            more.push_back(staged_library(staged));
            more.push_back(sized_library("slow", "SLOW", 4));
            more.push_back(sized_library("quick", "QUICK", 0.25));
            return more;
        }
        void couple(const char *net, const char *from, const char *to, double coupling) { coupled_wire(*this, corner, net, from, to, neighbour, coupling); }
        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(model::set_option(view, name, value));
        }
        std::shared_ptr<const Glitches> glitches(unsigned wanted = 0xf)
        {
            const le::ext::ReadView view = session.read();
            const auto made = engine->glitches(view, scenario, wanted);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            return made.value_or(nullptr);
        }
        Glitch glitch(const char *pin, NoiseRegion region = NoiseRegion::above_low)
        {
            const auto all = glitches();
            for (const Glitch &g : all->all())
                if (g.region == region && Noisy::receiver(*all, g) == pin)
                    return g;
            return {.region = region};
        }
        // Where the glitch at u2/A ends.
        std::string end(NoiseRegion region = NoiseRegion::above_low)
        {
            const Glitch g = glitch("u2/A", region);
            if (g.slack() >= 0)
                return "borne";
            if (g.dies_out)
                return "dies out";
            return g.reaches == graph::none ? "not followed" : netlist->pin_name(engine_pin(g.reaches));
        }
        Index engine_pin(VertexId v) { return glitches()->arrivals().graph().vertices()[v].pin; }
        std::string text(const std::vector<std::string> &args)
        {
            const le::ext::ReadView view = session.read();
            const auto made = report::glitches(*engine, view, args, "now");
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            return made.value_or("");
        }
    };
    // Couplings (fF) whose glitch the gates' input takes, and one it doesn't.
    constexpr double strong = 40, faint = 3;
}

// One that a gate doesn't pass on is no failure; one that gets to a register is, as before.
TEST(FollowedGlitches, DieOutOrReachARegister)
{
    for (const NoiseRegion region : {NoiseRegion::above_low, NoiseRegion::below_high})
    {
        SCOPED_TRACE(regions[static_cast<int>(region)]);
        Deep low(faint), high(strong);
        EXPECT_EQ(low.end(region), "dies out");
        const Glitch g = low.glitch("u2/A", region);
        EXPECT_LT(g.slack(), 0);
        EXPECT_FALSE(g.fails());
        EXPECT_EQ(high.end(region), "r/D");
        EXPECT_TRUE(high.glitch("u2/A", region).fails());
        low.option("follow_glitches", "false");
        EXPECT_EQ(low.end(region), "not followed");
        EXPECT_TRUE(low.glitch("u2/A", region).fails());
        EXPECT_EQ(low.glitch("u2/A", region).height, g.height);
    }
    // Beyond the rails nothing says what a gate does.
    Deep low(faint);
    for (const NoiseRegion region : {NoiseRegion::above_high, NoiseRegion::below_low})
    {
        EXPECT_EQ(low.end(region), "u2/A");
        EXPECT_TRUE(low.glitch("u2/A", region).fails());
    }
}

TEST(FollowedGlitches, StopWhereNothingSaysWhatComesOut)
{
    EXPECT_EQ(Deep(faint, {}).end(), "u2/A");
    EXPECT_EQ(Deep(strong, {"INV_X1"}).end(), "u3/A");
    // A gate it doesn't get to doesn't need data.
    EXPECT_EQ(Deep(faint, {"INV_X1"}).end(), "dies out");
    Deep other(faint, {"INV_X1", "BUF_X1"}, {staged_library({"INV_S1"}, {}, "same", "S1"), sized_library("none", "N1", 1)});
    other.swap("u2", "INV_S1");
    EXPECT_EQ(other.end(), "dies out");
    other.swap("u2", "INV_N1");
    EXPECT_EQ(other.end(), "u2/A");
}

TEST(FollowedGlitches, ReachAPort)
{
    const char *const verilog = "module out (a, b, clk, y, yb);\n  input a, b, clk;\n  output y, yb;\n  wire v, g;\n  INV_X1 u1 (.A(a), .Z(v));\n  INV_X1 u2 (.A(v), .Z(y));\n"
                                "  INV_X1 w1 (.A(b), .Z(g));\n  INV_X1 w2 (.A(g), .Z(yb));\nendmodule\n";
    EXPECT_EQ(Deep(strong, {"INV_X1"}, {}, verilog, "out").end(), "y");
    EXPECT_EQ(Deep(faint, {"INV_X1"}, {}, verilog, "out").end(), "dies out");
}

// A net on the way has a glitch of its own, which adds to the one that comes.
TEST(FollowedGlitches, AddTheNetsOwn)
{
    // Neither alone gets through.
    Deep f(10);
    f.couple("x", "u2/Z", "u3/A", 0);
    ASSERT_EQ(f.end(), "dies out");
    f.couple("x", "u2/Z", "u3/A", 15);
    EXPECT_EQ(f.end(), "r/D");
    EXPECT_TRUE(f.glitch("u3/A", NoiseRegion::below_high).dies_out);
    // Also where only the first one's type is asked for.
    const auto all = f.glitches(1u << static_cast<int>(NoiseRegion::above_low));
    EXPECT_TRUE(std::ranges::all_of(all->all(), [](const Glitch &g) { return g.region == NoiseRegion::above_low; }));
    const auto first = std::ranges::find_if(all->all(), [&](const Glitch &g) { return Noisy::receiver(*all, g) == "u2/A"; });
    ASSERT_NE(first, all->all().end());
    EXPECT_FALSE(first->dies_out);
    f.couple("x", "u2/Z", "u3/A", 0);
    EXPECT_EQ(f.end(), "dies out");
    // One of which nothing is left isn't to blame for the other.
    Deep other(faint);
    other.couple("x", "u2/Z", "u3/A", 80);
    EXPECT_EQ(other.end(), "dies out");
    EXPECT_TRUE(other.glitch("u3/A", NoiseRegion::below_high).fails());
}

// What the mode doesn't pass, a glitch doesn't get through either.
TEST(FollowedGlitches, FollowTheModesArcs)
{
    Deep disabled(strong);
    ASSERT_EQ(disabled.end(), "r/D");
    disabled.sdc({"set_disable_timing [get_cells u3]"});
    EXPECT_EQ(disabled.end(), "dies out");
    ASSERT_TRUE(disabled.session.write().undo());
    EXPECT_EQ(disabled.end(), "r/D");
}

// Two gates that hold each other: it ends, whatever is kept.
TEST(FollowedGlitches, EndInALoop)
{
    const char *const verilog = "module loop (a, b, s, clk, y, yb);\n  input a, b, s, clk;\n  output y, yb;\n  wire v, p, n, g;\n  INV_X1 u1 (.A(a), .Z(v));\n"
                                "  NAND2_X1 u2 (.A(v), .B(n), .Z(p));\n  NAND2_X1 u3 (.A(s), .B(p), .Z(n));\n  NOR2_X1 u4 (.A(p), .B(n), .Z(y));\n"
                                "  INV_X1 w1 (.A(b), .Z(g));\n  INV_X1 w2 (.A(g), .Z(yb));\nendmodule\n";
    const std::vector<std::string> staged{"INV_X1", "NAND2_X1", "NOR2_X1"};
    EXPECT_EQ(Deep(strong, staged, {}, verilog, "loop").end(), "y");
    EXPECT_EQ(Deep(strong, {"INV_X1", "NAND2_X1"}, {}, verilog, "loop").end().substr(0, 3), "u4/");
    EXPECT_EQ(Deep(faint, staged, {}, verilog, "loop").end(), "dies out");
}

// What it follows from: each change alone, and its undo.
TEST(FollowedGlitches, FollowTheirInputs)
{
    Deep f(strong, {"INV_X1", "BUF_X1"}, {staged_library({"INV_W1", "BUF_W1"}, {.conductance = 0.005}, "deaf", "W1")});
    ASSERT_EQ(f.end(), "r/D");
    const auto follows = [&](const char *what, const std::string &then, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        EXPECT_EQ(f.end(), then);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(f.end(), "r/D");
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_EQ(f.end(), then);
        ASSERT_TRUE(f.session.write().undo());
    };
    follows("the first gate's stages", "dies out", [&] { f.swap("u2", "INV_W1"); });
    follows("the second gate's stages", "dies out", [&] { f.swap("u3", "BUF_W1"); });
    follows("the first gate's load", "dies out", [&] { f.sdc({"set_load 2 [get_nets x]"}); });
    follows("the second gate's load", "dies out", [&] { f.sdc({"set_load 50 [get_nets z]"}); });
    follows("the limits on the way", "borne", [&] { f.option("glitch_min_height", "0.99"); });
    follows("follow_glitches", "not followed", [&] { f.option("follow_glitches", "false"); });
}

// With other libraries for early analysis: it fails when either's gates pass it on.
TEST(FollowedGlitches, InBothAnalyses)
{
    std::string deaf = staged_library({"INV_X1", "BUF_X1"}, {.conductance = 0.005});
    const std::string name = "library (sta_tt_0p9v)";
    ASSERT_NE(deaf.find(name), std::string::npos);
    deaf.replace(deaf.find(name), name.size(), "library (deaf)");
    Deep f(strong, {"INV_X1", "BUF_X1"}, {deaf});
    const auto use = [&](const char *late, const char *early)
    {
        le::ext::WriteView view = f.session.write("corner");
        const auto names = [](const char *first) { return std::vector<std::string>{first, "slow", "quick"}; };
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = names(late), .early_library_names = names(early)}));
    };
    const char *const open = "sta_tt_0p9v";
    use("deaf", "deaf");
    EXPECT_EQ(f.end(), "dies out");
    use(open, "deaf");
    EXPECT_EQ(f.end(), "r/D");
    use("deaf", open);
    EXPECT_EQ(f.end(), "r/D");
    use(open, open);
    EXPECT_EQ(f.end(), "r/D");
}

TEST(FollowedGlitches, SameWithAnyThreads)
{
    Deep f(strong);
    const auto kept = f.glitches();
    ASSERT_GT(std::ranges::count_if(kept->all(), [](const Glitch &g) { return g.reaches != graph::none; }), 1);
    const le::ext::ReadView view = f.session.read();
    const auto rc = f.engine->parasitics(view);
    ASSERT_TRUE(rc);
    for (const int threads : {1, 8})
    {
        util::Executor executor(threads);
        const auto arrivals = f.engine->arrivals(view, f.scenario);
        const auto again = Glitches::run(view.root(), *arrivals, *rc, Exclusions(view.root(), f.scenario, *f.netlist, nullptr), {.min_height = 0.05}, &executor);
        ASSERT_TRUE(again);
        ASSERT_EQ((*again)->all().size(), kept->all().size());
        for (std::size_t i = 0; i < kept->all().size(); ++i)
        {
            const Glitch &a = kept->all()[i], &b = (*again)->all()[i];
            EXPECT_TRUE(a.height == b.height && a.reaches == b.reaches && a.dies_out == b.dies_out) << i;
        }
    }
}

TEST(FollowedGlitches, ReportedAndStored)
{
    Deep low(faint), high(strong);
    const std::vector<std::string> args{"-types", "low_up"};
    const std::string dying = low.text(args);
    EXPECT_NE(dying.find("1 more receiver gets a higher glitch than it bears, which dies out in the gates behind (follow_glitches)."), std::string::npos) << dying;
    EXPECT_EQ(dying.find("u2/A"), std::string::npos) << dying;
    EXPECT_EQ(lines(dying, "low_up").back().at(0), "0") << dying;
    const std::string listed = low.text({"-types", "low_up", "-with_passing"});
    EXPECT_NE(listed.find("Reaches"), std::string::npos) << listed;
    const auto row = lines(listed, " u2/A").at(0);
    EXPECT_EQ((std::vector(row.end() - 2, row.end())), (std::vector<std::string>{"dies", "out"}));
    const std::string failing = high.text(args);
    EXPECT_EQ(lines(failing, " u2/A").at(0).back(), "r/D") << failing;
    EXPECT_EQ(failing.find("dies out"), std::string::npos) << failing;
    // Not followed: the report has nothing of it.
    high.option("follow_glitches", "false");
    EXPECT_EQ(high.text(args).find("Reaches"), std::string::npos);
    high.option("follow_glitches", "true");

    const auto of = [&](Deep &f)
    {
        f.option("glitches", "true");
        std::vector<std::string> out;
        for (const Stored &s : stored(f, update(f)))
            if (s.glitch.receiver == "u2/A" && (s.glitch.type == le::StaGlitchType::LOW_UP || s.glitch.type == le::StaGlitchType::HIGH_DOWN))
                out.push_back(s.glitch.reaches);
        return out;
    };
    EXPECT_EQ(of(low), std::vector<std::string>{});
    EXPECT_EQ(of(high), (std::vector<std::string>{"r/D", "r/D"}));
}
