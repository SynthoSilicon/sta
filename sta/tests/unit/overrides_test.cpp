// Overridden delays, transitions and checks (STA-053, plan §5.7.8): what they
// replace and what they add to, what is refused, and that timing follows them.

#include "check_fixture.hpp"

#include "model/scenario.hpp"
#include "report/delay_calculation.hpp"
#include "report/paths.hpp"

#include <gtest/gtest.h>

#include <unistd.h>

#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

using namespace sta::test;
using sta::netlist::Index;

namespace
{
    using Pin = le::OccurrenceOf<le::PinId>;
    using Rf = le::StaRiseFall;
    using Mm = le::StaMinMax;
    using Kind = le::StaArcKind;
    using Library = le::StaLibraryCheck;

    struct Overriding : Checks
    {
        explicit Overriding(const std::string &design = "reg2reg", const std::string &text = {}) : Checks(design, text)
        {
            if (design == "reg2reg")
                sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.2 -clock clk [get_ports {a b rst_n}]",
                     "set_output_delay 0.3 -clock clk [get_ports out]", "set_input_transition 0.05 [all_inputs]", "set_load 0.01 [all_outputs]"});
        }

        // A pin by its full name; a top port has none.
        Pin pin(std::string_view name) const
        {
            const Index p = netlist->find_pin(name);
            EXPECT_NE(p, sta::netlist::none) << name;
            return netlist->pins()[p].is_port() ? Pin{} : netlist->pin_occurrence(p);
        }
        le::PortId port(std::string_view name) const { return netlist->pins()[netlist->find_pin(name)].port; }

        std::expected<le::StaDelayOverrideId, std::string> delay(Kind kind, const char *from, const char *to, double value, bool add = false, Rf rf = Rf::BOTH,
                                                                  Mm mm = Mm::BOTH)
        {
            return session.write("override").create_sta_delay_override({.scenario = scenario,
                                                                         .kind = kind,
                                                                         .from = pin(from),
                                                                         .from_port = port(from),
                                                                         .to = pin(to),
                                                                         .to_port = port(to),
                                                                         .rf = rf,
                                                                         .min_max = mm,
                                                                         .add = add,
                                                                         .value = value});
        }
        std::expected<le::StaTransitionOverrideId, std::string> transition(const char *at, double value, Rf rf = Rf::BOTH, Mm mm = Mm::BOTH)
        {
            return session.write("override").create_sta_transition_override(
                {.scenario = scenario, .pin = pin(at), .port = port(at), .rf = rf, .min_max = mm, .value = value});
        }
        std::expected<le::StaCheckOverrideId, std::string> check(Library check, const char *from, const char *to, double value, bool add = false, Rf rf = Rf::BOTH)
        {
            return session.write("override").create_sta_check_override(
                {.scenario = scenario, .check = check, .from = pin(from), .to = pin(to), .rf = rf, .add = add, .value = value});
        }

        std::shared_ptr<const DelayCalc> delays()
        {
            const le::ext::ReadView view = session.read();
            return *engine->delay_calc(view, scenario);
        }
        // What a path has for an arc's delay, and that without increments.
        struct Seen
        {
            double on_path, calculated;
        };
        Seen edge(const char *from, const char *to, int mm = late, int out = rise)
        {
            const auto clocks = arrivals();
            const DelayCalc &d = *clocks->delays_ptr();
            Seen seen{std::numeric_limits<double>::quiet_NaN(), 0};
            d.graph().for_each_in(d.graph().vertex(netlist->find_pin(to), true),
                                  [&](EdgeId e)
                                  {
                                      if (d.graph().vertices()[d.graph().edges()[e].from].pin != netlist->find_pin(from))
                                          return;
                                      for (int in : {rise, fall})
                                          if (d.edge(e).has(mm, in, out))
                                              seen = {clocks->data_delay(e, mm, in, out), d.edge(e).delay[mm][in][out]};
                                  });
            EXPECT_TRUE(is_set(seen.on_path)) << from << " " << to;
            return seen;
        }
        double slew(const char *at, int mm = late, int rf = rise)
        {
            const auto d = delays();
            return d->transition_measure().to_table(d->slew(d->graph().vertex(netlist->find_pin(at), true), mm, rf), rf);
        }

        // The kept timing is what a new engine works out.
        void same_as_new()
        {
            const le::ext::ReadView view = session.read();
            sta::Engine fresh(ctx.other("liberty").value());
            const auto a = engine->slacks(view, scenario), b = fresh.slacks(view, scenario);
            ASSERT_TRUE(a && b);
            ASSERT_EQ((*a)->endpoints().size(), (*b)->endpoints().size());
            for (std::size_t i = 0; i < (*a)->endpoints().size(); ++i)
                ASSERT_EQ((*a)->endpoints()[i].slack, (*b)->endpoints()[i].slack) << i;
        }
        std::vector<double> all()
        {
            std::vector<double> out;
            const Slacks &s = slacks();
            for (const EndpointSlack &e : s.endpoints())
                out.push_back(e.slack);
            for (const char *at : {"g1/Z", "g2/B", "r3/D"})
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        out.push_back(slew(at, mm, rf));
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    out.push_back(edge("g1/A", "g1/Z", mm, rf).on_path);
            return out;
        }
    };

    std::string refusal(const auto &made) { return made ? "" : made.error(); }
}

TEST(Overrides, AbsoluteAndIncremental)
{
    Overriding f;
    f.sdc({"set_timing_derate -late 1.1", "set_timing_derate -early 0.9"});
    const auto before = f.edge("g1/A", "g1/Z"), before_fall = f.edge("g1/A", "g1/Z", late, fall), before_early = f.edge("g1/A", "g1/Z", early);
    expect_near(before.on_path, 1.1 * before.calculated);
    // Increments aren't derated, and add up.
    ASSERT_TRUE(f.delay(Kind::CELL, "g1/A", "g1/Z", 0.02 * ns, true));
    ASSERT_TRUE(f.delay(Kind::CELL, "g1/A", "g1/Z", -0.005 * ns, true, Rf::RISE, Mm::MAX));
    expect_near(f.edge("g1/A", "g1/Z").on_path, 1.1 * before.calculated + 0.015 * ns);
    expect_near(f.edge("g1/A", "g1/Z", late, fall).on_path, 1.1 * before_fall.calculated + 0.02 * ns);
    expect_near(f.edge("g1/A", "g1/Z", early).on_path, 0.9 * before_early.calculated + 0.02 * ns);
    // An absolute one replaces the calculated delay only, though it comes later.
    ASSERT_TRUE(f.delay(Kind::CELL, "g1/A", "g1/Z", 0.1 * ns, false, Rf::RISE, Mm::MAX));
    expect_near(f.edge("g1/A", "g1/Z").calculated, 0.1 * ns);
    expect_near(f.edge("g1/A", "g1/Z").on_path, 0.125 * ns);
    expect_near(f.edge("g1/A", "g1/Z", late, fall).on_path, 1.1 * before_fall.calculated + 0.02 * ns);
    // The last absolute one counts.
    ASSERT_TRUE(f.delay(Kind::CELL, "g1/A", "g1/Z", 0.2 * ns));
    expect_near(f.edge("g1/A", "g1/Z").on_path, 0.235 * ns);
    expect_near(f.edge("g1/A", "g1/Z", early).on_path, 0.2 * ns);
    // The other input's arc isn't overridden.
    EXPECT_FALSE(f.delays()->overrides()->delays.empty());
    EXPECT_NE(f.edge("g1/B", "g1/Z").calculated, 0.2 * ns);
}

TEST(Overrides, NetsAndPorts)
{
    Overriding f;
    ASSERT_TRUE(f.delay(Kind::NET, "g1/Z", "g2/A1", 0.03 * ns));
    ASSERT_TRUE(f.delay(Kind::NET, "a", "r1/D", 0.04 * ns));
    ASSERT_TRUE(f.delay(Kind::NET, "r3/Q", "out", 0.05 * ns, true));
    const double before = f.slack("r1/D", CheckKind::setup);
    expect_near(f.edge("g1/Z", "g2/A1").on_path, 0.03 * ns);
    expect_near(f.edge("a", "r1/D").on_path, 0.04 * ns);
    expect_near(f.edge("r3/Q", "out").on_path, 0.05 * ns);
    ASSERT_TRUE(f.delay(Kind::NET, "a", "r1/D", 0.06 * ns));
    expect_near(f.slack("r1/D", CheckKind::setup), before - 0.02 * ns);
    // A net's own override counts though the net is ideal.
    f.sdc({"set_ideal_network -no_propagate [get_nets n1]"});
    expect_near(f.edge("g1/Z", "g2/A1").on_path, 0.03 * ns);
}

// On a clock's way, and early and late apart.
TEST(Overrides, ClockPath)
{
    Overriding f;
    const double setup = f.slack("r3/D", CheckKind::setup), hold = f.slack("r3/D", CheckKind::hold);
    ASSERT_TRUE(f.delay(Kind::NET, "ckb/Z", "r3/CK", 0.05 * ns, true));
    expect_near(f.slack("r3/D", CheckKind::setup), setup + 0.05 * ns);
    expect_near(f.slack("r3/D", CheckKind::hold), hold - 0.05 * ns);
    f.undo();
    ASSERT_TRUE(f.delay(Kind::NET, "ckb/Z", "r3/CK", 0.05 * ns, true, Rf::RISE, Mm::MIN));
    expect_near(f.slack("r3/D", CheckKind::setup), setup + 0.05 * ns);
    expect_near(f.slack("r3/D", CheckKind::hold), hold);
}

TEST(Overrides, Transitions)
{
    Overriding f;
    const double delay = f.edge("g2/A1", "g2/Z").calculated, driver = f.slew("g1/Z"), other = f.slew("g2/A1", early, rise);
    ASSERT_TRUE(f.transition("g2/A1", 0.3 * ns, Rf::BOTH, Mm::MAX));
    expect_near(f.slew("g2/A1"), 0.3 * ns);
    EXPECT_EQ(f.slew("g2/A1", early, rise), other);
    EXPECT_EQ(f.slew("g1/Z"), driver);
    EXPECT_GT(f.edge("g2/A1", "g2/Z").calculated, delay);
    // At a driver, its loads have it too; at a port, instead of set_input_transition.
    ASSERT_TRUE(f.transition("r2/Q", 0.2 * ns));
    expect_near(f.slew("g1/B"), 0.2 * ns);
    ASSERT_TRUE(f.transition("b", 0.4 * ns, Rf::FALL));
    expect_near(f.slew("b"), 0.05 * ns);
    expect_near(f.slew("b", late, fall), 0.4 * ns);
    expect_near(f.slew("r2/D", late, fall), 0.4 * ns);
}

TEST(Overrides, LibraryChecks)
{
    Overriding f;
    f.sdc({"set_timing_derate -late -cell_check 1.2"});
    const Check setup = f.worst("r3/D", CheckKind::setup), hold = f.worst("r3/D", CheckKind::hold);
    ASSERT_TRUE(f.check(Library::SETUP, "r3/CK", "r3/D", 0.01 * ns, true));
    expect_near(f.worst("r3/D", CheckKind::setup).value, setup.value + 0.01 * ns);
    ASSERT_TRUE(f.check(Library::SETUP, "r3/CK", "r3/D", 0.1 * ns));
    expect_near(f.worst("r3/D", CheckKind::setup).value, 0.13 * ns);
    EXPECT_EQ(f.worst("r3/D", CheckKind::hold).value, hold.value);
    ASSERT_TRUE(f.check(Library::HOLD, "r3/CK", "r3/D", -0.02 * ns, false, hold.rf == rise ? Rf::RISE : Rf::FALL));
    for (const Check &c : f.at("r3/D", CheckKind::hold))
        EXPECT_EQ(c.value == -0.02 * ns, c.rf == hold.rf);
    const Check recovery = f.worst("r1/RN", CheckKind::recovery), removal = f.worst("r1/RN", CheckKind::removal);
    ASSERT_TRUE(f.check(Library::RECOVERY, "r1/CK", "r1/RN", 0.02 * ns, true));
    ASSERT_TRUE(f.check(Library::REMOVAL, "r1/CK", "r1/RN", 0.03 * ns, true));
    expect_near(f.worst("r1/RN", CheckKind::recovery).slack(), recovery.slack() - 0.02 * ns);
    expect_near(f.worst("r1/RN", CheckKind::removal).slack(), removal.slack() - 0.03 * ns);
}

TEST(Overrides, NoChangeChecks)
{
    const char *const library = R"(library (still) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (STILL_X1) {
    pin (CK) { direction : input; clock : true; capacitance : 0.002; }
    pin (H) { direction : input; capacitance : 0.002;
      timing () { related_pin : "CK"; timing_type : nochange_high_high; rise_constraint (scalar) { values ("0.03"); } fall_constraint (scalar) { values ("0.05"); } } }
  }
}
)";
    const char *const design = "module STILL_X1 (CK, H);\n  input CK, H;\nendmodule\nmodule quiet (clk, d);\n  input clk, d;\n  STILL_X1 s (.CK(clk), .H(d));\nendmodule\n";
    struct Quiet : Checks
    {
        Quiet(const char *design, const char *library) : Checks("quiet", design, {library}) {}
    } f(design, library);
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]"});
    const auto override_one = [&](Library check, double value)
    {
        return f.session.write("override").create_sta_check_override({.scenario = f.scenario,
                                                                       .check = check,
                                                                       .from = f.netlist->pin_occurrence(f.netlist->find_pin("s/CK")),
                                                                       .to = f.netlist->pin_occurrence(f.netlist->find_pin("s/H")),
                                                                       .value = value});
    };
    const double hold = f.worst("s/H", CheckKind::nochange_hold).value;
    ASSERT_TRUE(override_one(Library::NOCHANGE_SETUP, 0.2 * ns));
    EXPECT_EQ(f.worst("s/H", CheckKind::nochange_setup).value, 0.2 * ns);
    EXPECT_EQ(f.worst("s/H", CheckKind::nochange_hold).value, hold);
    ASSERT_TRUE(override_one(Library::NOCHANGE_HOLD, 0.3 * ns));
    EXPECT_EQ(f.worst("s/H", CheckKind::nochange_hold).value, 0.3 * ns);
    EXPECT_NE(refusal(override_one(Library::SETUP, 0.2 * ns)).find("STA-SCN-013"), std::string::npos);
}

TEST(Overrides, OfNothingRefused)
{
    Overriding f;
    const auto refused = [](const auto &made, const char *what)
    {
        const std::string text = refusal(made);
        EXPECT_NE(text.find("STA-SCN-013"), std::string::npos) << what;
        EXPECT_NE(text.find(what), std::string::npos) << text;
    };
    refused(f.delay(Kind::CELL, "g1/Z", "g1/A", ns), "no cell arc goes from g1/Z to g1/A");
    refused(f.delay(Kind::CELL, "g1/A", "g2/Z", ns), "no cell arc");
    refused(f.delay(Kind::CELL, "r3/CK", "r3/D", ns), "no cell arc");
    refused(f.delay(Kind::CELL, "a", "r1/D", ns), "no cell arc");
    refused(f.delay(Kind::NET, "g1/A", "g1/Z", ns), "no net goes from g1/A to g1/Z");
    refused(f.delay(Kind::NET, "g1/Z", "r3/D", ns), "no net");
    refused(f.delay(Kind::NET, "g2/A1", "g1/Z", ns), "name its driver, then a load");
    refused(f.delay(Kind::NET, "a", "r2/D", ns), "no net");
    refused(f.delay(Kind::NET, "a", "b", ns), "no net");
    refused(f.check(Library::RECOVERY, "r3/CK", "r3/D", ns), "no recovery check of r3/D against r3/CK");
    refused(f.check(Library::SETUP, "r3/D", "r3/CK", ns), "no setup check");
    refused(f.check(Library::SETUP, "r1/CK", "r3/D", ns), "no setup check");
    const double nan = std::numeric_limits<double>::quiet_NaN(), infinite = std::numeric_limits<double>::infinity();
    refused(f.delay(Kind::NET, "g1/Z", "g2/A1", nan), "must be a number");
    refused(f.check(Library::SETUP, "r3/CK", "r3/D", infinite), "must be a number");
    refused(f.transition("g1/Z", nan), "must be a number");
    refused(f.transition("g1/Z", -ns), "can't be negative");
    {
        le::ext::WriteView view = f.session.write("ends");
        refused(view.create_sta_transition_override({.scenario = f.scenario, .value = ns}), "needs one place");
        refused(view.create_sta_transition_override({.scenario = f.scenario, .pin = f.pin("g1/Z"), .port = f.port("a"), .value = ns}), "needs one place");
        refused(view.create_sta_delay_override({.scenario = f.scenario, .kind = Kind::NET, .from = f.pin("g1/Z"), .value = ns}), "needs one end");
        view.fail();
    }
    const auto made = f.transition("g1/Z", 0.1 * ns);
    ASSERT_TRUE(made);
    refused(f.session.write("update").update_sta_transition_override(*made, {.value = -ns}), "can't be negative");
    refused(f.session.write("update").update_sta_transition_override(*made, {.pin = Pin{}}), "needs one place");
}

// Also where a port says no net and is on the one of its name.
class OverridesAcross : public testing::TestWithParam<bool>
{
};
TEST_P(OverridesAcross, TheHierarchy)
{
    // Two of one block: n is a net through both, and w one that a block passes on.
    Overriding f("across", "module across_block (i, o, p, q);\n  input i, p;\n  output o, q;\n  wire m;\n  INV_X1 g0 (.A(i), .Z(m));\n  INV_X1 g1 (.A(m), .Z(o));\n"
                          "  assign q = p;\nendmodule\n"
                          "module across (a, b, y, z);\n  input a, b;\n  output y, z;\n  wire n, w, x;\n"
                          "  across_block u0 (.i(a), .o(n), .p(w), .q(x));\n  across_block u1 (.i(n), .o(y), .p(b), .q());\n"
                          "  INV_X1 d (.A(b), .Z(w));\n  INV_X1 e (.A(x), .Z(z));\nendmodule\n");
    if (GetParam())
    {
        le::ext::WriteView view = f.session.write("ports");
        const le::Root &root = view.root();
        std::vector<le::PortId> ports;
        for (const le::DesignId design : {f.top, root.get_design_by_name(root.get_design(f.top)->library, "across_block")})
            for (const le::PortId port : root.get_schematic_ports(root.get_design_schematic(design)))
                ports.push_back(port);
        ASSERT_EQ(ports.size(), 8u);
        for (const le::PortId port : ports)
            ASSERT_TRUE(view.update_port(port, {.net = le::NetId{}}));
    }
    ASSERT_TRUE(f.delay(Kind::NET, "u0/g1/Z", "u1/g0/A", 0.02 * ns));
    ASSERT_TRUE(f.delay(Kind::NET, "a", "u0/g0/A", 0.03 * ns));
    ASSERT_TRUE(f.delay(Kind::NET, "u1/g1/Z", "y", 0.04 * ns));
    const auto through = f.delay(Kind::NET, "d/Z", "e/A", 0.05 * ns);
    ASSERT_TRUE(through) << through.error();
    ASSERT_TRUE(f.delay(Kind::CELL, "u1/g0/A", "u1/g0/Z", 0.06 * ns));
    const auto of = [&](const char *from, const char *to) { return f.edge(from, to).calculated; };
    expect_near(of("u0/g1/Z", "u1/g0/A"), 0.02 * ns);
    expect_near(of("a", "u0/g0/A"), 0.03 * ns);
    expect_near(of("u1/g1/Z", "y"), 0.04 * ns);
    expect_near(of("d/Z", "e/A"), 0.05 * ns);
    expect_near(of("u1/g0/A", "u1/g0/Z"), 0.06 * ns);
    // Only in the one place.
    EXPECT_NE(of("u0/g0/A", "u0/g0/Z"), 0.06 * ns);
    EXPECT_NE(refusal(f.delay(Kind::NET, "u0/g1/Z", "u0/g0/A", ns)).find("no net"), std::string::npos);
    EXPECT_NE(refusal(f.delay(Kind::CELL, "u0/g0/A", "u1/g0/Z", ns)).find("no cell arc"), std::string::npos);
}
INSTANTIATE_TEST_SUITE_P(PortsWithANetAndWithout, OverridesAcross, testing::Bool());

TEST(Overrides, OnlyTheirScenario)
{
    Overriding f;
    le::StaScenarioId other;
    {
        le::ext::WriteView view = f.session.write("scenario");
        le::StaScenarioData d = *view.root().get_sta_scenario(f.scenario);
        d.name = "other";
        other = *view.create_sta_scenario(d);
    }
    const auto before = f.all();
    std::swap(f.scenario, other);
    ASSERT_TRUE(f.delay(Kind::CELL, "g1/A", "g1/Z", 0.2 * ns));
    EXPECT_NE(f.all(), before);
    std::swap(f.scenario, other);
    EXPECT_EQ(f.all(), before);
}

// Each field of each override, changed alone between two reads of kept timing;
// and undo, redo and delete.
TEST(Overrides, TimingFollowsThem)
{
    Overriding f;
    f.sdc({"set_timing_derate -late 1.05"});
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "inc_full_threshold", "1"));
    }
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        const auto base = f.all();
        change();
        const auto changed = f.all();
        EXPECT_NE(changed, base);
        f.same_as_new();
        f.undo();
        EXPECT_EQ(f.all(), base);
        f.same_as_new();
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_EQ(f.all(), changed);
        EXPECT_FALSE(f.engine->worked(f.scenario).delays_full);
    };
    le::StaDelayOverrideId cell, more;
    le::StaTransitionOverrideId slew;
    le::StaCheckOverrideId setup;
    follows("a cell's delay", [&] { cell = f.delay(Kind::CELL, "g1/A", "g1/Z", 0.3 * ns).value(); });
    follows("an increment", [&] { more = f.delay(Kind::CELL, "g1/A", "g1/Z", 0.1 * ns, true).value(); });
    follows("a transition", [&] { slew = f.transition("g2/B", 0.2 * ns).value(); });
    follows("a check", [&] { setup = f.check(Library::SETUP, "r3/CK", "r3/D", 0.2 * ns).value(); });
    const auto update = [&](auto edit)
    {
        return [&f, edit]
        {
            le::ext::WriteView view = f.session.write("update");
            const auto done = edit(view);
            ASSERT_TRUE(done) << done.error();
        };
    };
    follows("its value", update([&](auto &view) { return view.update_sta_delay_override(cell, {.value = 0.4 * ns}); }));
    follows("its transition", update([&](auto &view) { return view.update_sta_delay_override(cell, {.rf = Rf::FALL}); }));
    follows("the increment's value", update([&](auto &view) { return view.update_sta_delay_override(more, {.value = 0.2 * ns}); }));
    follows("the increment's analysis", update([&](auto &view) { return view.update_sta_delay_override(more, {.min_max = Mm::MIN}); }));
    follows("the increment instead of the delay", update([&](auto &view) { return view.update_sta_delay_override(more, {.add = false}); }));
    follows("the transition's value", update([&](auto &view) { return view.update_sta_transition_override(slew, {.value = 0.3 * ns}); }));
    follows("the transition's edge", update([&](auto &view) { return view.update_sta_transition_override(slew, {.rf = Rf::RISE}); }));
    follows("the transition's analysis", update([&](auto &view) { return view.update_sta_transition_override(slew, {.min_max = Mm::MIN}); }));
    follows("the check's value", update([&](auto &view) { return view.update_sta_check_override(setup, {.value = 0.3 * ns}); }));
    follows("the check added to", update([&](auto &view) { return view.update_sta_check_override(setup, {.add = true}); }));
    follows("the check taken away", update([&](auto &view) { return view.delete_sta_check_override(setup); }));
    follows("the transition taken away", update([&](auto &view) { return view.delete_sta_transition_override(slew); }));
    follows("the first delay taken away", update([&](auto &view) { return view.delete_sta_delay_override(cell); }));
}

// What else their use depends on: the thresholds a transition is given between, the
// derates, and the cell that has the arc.
TEST(Overrides, TimingFollowsWhatTheyAreUsedWith)
{
    Overriding f;
    ASSERT_TRUE(f.transition("g2/A1", 0.3 * ns));
    ASSERT_TRUE(f.delay(Kind::CELL, "g1/A", "g1/Z", 0.2 * ns));
    ASSERT_TRUE(f.check(Library::SETUP, "r3/CK", "r3/D", 0.1 * ns));
    const auto option = [&](const char *name, const char *value)
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, name, value));
    };
    const double before = f.edge("g2/A1", "g2/Z").calculated;
    option("transition_lower_pct", "30");
    EXPECT_GT(f.edge("g2/A1", "g2/Z").calculated, before); // as slow over less of the swing
    expect_near(f.slew("g2/A1"), 0.3 * ns);
    f.same_as_new();
    f.undo();
    EXPECT_EQ(f.edge("g2/A1", "g2/Z").calculated, before);
    f.sdc({"set_timing_derate -late 1.1"});
    expect_near(f.edge("g1/A", "g1/Z").on_path, 0.22 * ns);
    f.sdc({"set_timing_derate -late -cell_check 1.3"});
    expect_near(f.worst("r3/D", CheckKind::setup).value, 0.13 * ns);
    f.same_as_new();
}

// Taking the first of two away and putting it back keeps which one is the last.
TEST(Overrides, DeleteAndUndoGiveTheSameTiming)
{
    Overriding f;
    const auto none = f.all();
    const auto first = f.delay(Kind::CELL, "g1/A", "g1/Z", 0.3 * ns), second = f.delay(Kind::CELL, "g1/A", "g1/Z", 0.1 * ns);
    const auto both = f.all();
    ASSERT_TRUE(f.session.write("delete").delete_sta_delay_override(*second));
    expect_near(f.edge("g1/A", "g1/Z").calculated, 0.3 * ns);
    f.undo();
    ASSERT_TRUE(f.session.write("delete").delete_sta_delay_override(*first));
    EXPECT_EQ(f.all(), both);
    f.undo();
    EXPECT_EQ(f.all(), both);
    {
        le::ext::WriteView view = f.session.write("delete");
        ASSERT_TRUE(view.delete_sta_delay_override(*first));
        ASSERT_TRUE(view.delete_sta_delay_override(*second));
    }
    EXPECT_EQ(f.all(), none);
    for (int i = 0; i < 3; ++i)
        f.undo();
    EXPECT_EQ(f.all(), none);
}

// An edit can take away what an override is of: it is said, and comes back.
TEST(Overrides, WhatIsGone)
{
    Overriding f;
    ASSERT_TRUE(f.delay(Kind::NET, "g1/Z", "g2/A1", 0.3 * ns));
    ASSERT_TRUE(f.transition("g1/Z", 0.1 * ns));
    ASSERT_TRUE(f.check(Library::SETUP, "r3/CK", "r3/D", 0.2 * ns));
    const auto before = f.all();
    EXPECT_EQ(f.reported("STA-DLY-009"), 0u);
    {
        le::ext::WriteView view = f.session.write("delete");
        const le::Root &root = view.root();
        const le::SchematicId top = root.get_instance(root.get_pin(f.pin("g1/Z").id)->instance)->schematic;
        ASSERT_TRUE(view.delete_instance(root.get_instance_by_name(top, "g1")));
        ASSERT_TRUE(view.delete_instance(root.get_instance_by_name(top, "r3")));
    }
    (void)f.slacks();
    const auto said = f.engine->messages().count("STA-DLY-009");
    ASSERT_TRUE(said);
    f.same_as_new();
    f.undo();
    EXPECT_EQ(f.all(), before);
}

TEST(Overrides, SavedWithTheDesign)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / std::format("sta_overrides_{}.led", getpid());
    {
        Overriding f;
        ASSERT_TRUE(f.delay(Kind::NET, "a", "r1/D", 0.02 * ns, true, Rf::FALL, Mm::MAX));
        ASSERT_TRUE(f.delay(Kind::CELL, "g1/A", "g1/Z", 0.03 * ns));
        ASSERT_TRUE(f.transition("g1/Z", 0.1 * ns, Rf::RISE, Mm::MIN));
        ASSERT_TRUE(f.check(Library::HOLD, "r3/CK", "r3/D", -0.01 * ns, true, Rf::RISE));
        ASSERT_TRUE(f.session.write().write_db(path.string()));
    }
    le::Session reopened;
    ASSERT_TRUE(reopened.write().read_db(path.string()));
    std::filesystem::remove(path);
    le::StaDelayOverrideId second;
    {
        const auto view = reopened.read();
        const le::Root &root = view.root();
        const le::StaScenarioId s = sta::model::scenarios(root).at(0);
        ASSERT_EQ(root.get_sta_scenario_delay_overrides(s).size(), 2u);
        const le::StaDelayOverrideData &net = *root.get_sta_delay_override(root.get_sta_scenario_delay_overrides(s)[0]);
        EXPECT_EQ(net.kind, Kind::NET);
        EXPECT_EQ(root.get_port(net.from_port)->name, "a");
        EXPECT_EQ(root.get_pin(net.to.id)->name, "D");
        EXPECT_TRUE(net.add && net.rf == Rf::FALL && net.min_max == Mm::MAX);
        EXPECT_DOUBLE_EQ(net.value, 0.02 * ns);
        second = root.get_sta_scenario_delay_overrides(s)[1];
        EXPECT_EQ(root.get_pin(root.get_sta_delay_override(second)->from.id)->name, "A");
        ASSERT_EQ(root.get_sta_scenario_transition_overrides(s).size(), 1u);
        const le::StaTransitionOverrideData &t = *root.get_sta_transition_override(root.get_sta_scenario_transition_overrides(s)[0]);
        EXPECT_TRUE(root.get_pin(t.pin.id)->name == "Z" && t.rf == Rf::RISE && t.min_max == Mm::MIN);
        ASSERT_EQ(root.get_sta_scenario_check_overrides(s).size(), 1u);
        const le::StaCheckOverrideData &c = *root.get_sta_check_override(root.get_sta_scenario_check_overrides(s)[0]);
        EXPECT_TRUE(c.check == Library::HOLD && root.get_pin(c.to.id)->name == "D" && c.add && c.rf == Rf::RISE);
        EXPECT_DOUBLE_EQ(c.value, -0.01 * ns);
    }
    // Before its libraries are read again, a value can change.
    const auto updated = reopened.write("update").update_sta_delay_override(second, {.value = 0.05 * ns});
    EXPECT_TRUE(updated) << updated.error();
}

TEST(Overrides, Reports)
{
    Overriding f;
    ASSERT_TRUE(f.delay(Kind::CELL, "g1/A", "g1/Z", 0.1 * ns));
    ASSERT_TRUE(f.delay(Kind::CELL, "g1/B", "g1/Z", 0.1 * ns));
    ASSERT_TRUE(f.delay(Kind::NET, "g2/Z", "r3/D", 0.02 * ns, true));
    ASSERT_TRUE(f.check(Library::SETUP, "r3/CK", "r3/D", 0.02 * ns));
    const le::ext::ReadView view = f.session.read();
    const auto lines = [&](std::vector<std::string> args)
    {
        args.insert(args.end(), {"-to", "r3/D"});
        const auto text = sta::report::report_paths(*f.engine, view, args, "2026-01-02 03:04:05");
        EXPECT_TRUE(text) << (text ? "" : text.error().text);
        std::vector<std::string> out;
        std::istringstream in(text ? *text : "");
        for (std::string line; std::getline(in, line);)
            if (line.find("override") != std::string::npos)
                out.push_back(line);
        return out;
    };
    const auto rows = lines({"-check", "setup"});
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_NE(rows[0].find("-> Z"), std::string::npos) << rows[0];
    EXPECT_NE(rows[1].find("r3/D"), std::string::npos) << rows[1];
    EXPECT_NE(rows[2].find("setup time of end, override"), std::string::npos) << rows[2];
    const auto split = lines({"-check", "setup", "-split_nets"});
    ASSERT_EQ(split.size(), 3u);
    EXPECT_NE(split[1].find("n2"), std::string::npos) << split[1];
    EXPECT_TRUE(lines({"-check", "hold", "-through", "g1/Z"}).size() == 2u);

    sta::report::DelayCalculationOptions options;
    options.min_max = late;
    const auto delays = f.engine->delay_calc(view, f.scenario);
    ASSERT_TRUE(delays);
    const auto calculation = [&](const char *from, const char *to)
    {
        const auto text = sta::report::delay_calculation(**delays, f.netlist->find_pin(from), f.netlist->find_pin(to), options);
        EXPECT_TRUE(text) << (text ? "" : text.error().text);
        return text ? *text : "";
    };
    EXPECT_NE(calculation("g1/A", "g1/Z").find("Override instead of the calculated delay: "), std::string::npos);
    EXPECT_NE(calculation("g2/Z", "r3/D").find("Override, added to it on paths: "), std::string::npos);
    EXPECT_EQ(calculation("g1/Z", "g2/A1").find("verride"), std::string::npos);
}
