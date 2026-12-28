// What a design with several supplies lacks or has wrong (plan §5.11.5).

#include "report/audit.hpp"
#include "report_fixture.hpp"
#include "upf/voltage_checks.hpp"
#include "upf_lines.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    using namespace sta::test;
    using Found = std::map<std::string, std::string>; // pin or cell: why

    std::string mv_library()
    {
        std::ifstream in(liberty_data_dir / "sta_tt_0p9v_mv.lib");
        std::stringstream out;
        out << in.rdbuf();
        return out.str();
    }

    // One of each way from a buffer `from` on VDD_A to a buffer on VDD_B; VDD_S is switched from VDD_A.
    const std::string ways = R"(
module LSLH_MV_X1 (A, Z); input A; output Z; endmodule
module LSHL_MV_X1 (A, Z); input A; output Z; endmodule
module LSLHEN_MV_X1 (A, EN, Z); input A, EN; output Z; endmodule
module ISO_MV_X1 (A, ISO, Z); input A, ISO; output Z; endmodule
module AOBUF_MV_X1 (A, Z); input A; output Z; endmodule
module ways (d, en, q);
  input d, en;
  output [5:0] q;
  wire n, w1, w2, w3, w4, w5;
  BUF_X1 from (.A(d), .Z(n));
  BUF_X1 plain (.A(n), .Z(q[0]));
  LSLH_MV_X1 ls (.A(n), .Z(w1));
  BUF_X1 after_ls (.A(w1), .Z(q[1]));
  LSLHEN_MV_X1 en_ls (.A(n), .EN(en), .Z(w2));
  BUF_X1 after_en (.A(w2), .Z(q[2]));
  ISO_MV_X1 iso (.A(n), .ISO(en), .Z(w3));
  BUF_X1 after_iso (.A(w3), .Z(q[3]));
  LSLH_X1 one (.A(n), .Z(w4));
  ISO_X1 one_iso (.A(w4), .ISO(en), .Z(q[4]));
  AOBUF_MV_X1 ao (.A(d), .Z(q[5]));
endmodule
)";

    struct Ways : TextReports
    {
        Ways() : TextReports("ways", ways, {mv_library()})
        {
            upf_lines(*this, {"create_power_domain PD -include_scope", "create_supply_net VDD_A", "create_supply_net VDD_B", "create_supply_net VDD_S", "create_supply_net VSS",
                              "set_domain_supply_net PD -primary_power_net VDD_B -primary_ground_net VSS",
                              "create_power_switch SW -domain PD -input_supply_port {vin VDD_A} -output_supply_port {vout VDD_S} -control_port {sleep en} -on_state {on vin {!sleep}}",
                              "connect_supply_net VDD_S -pins {from/VDD ls/VDDL en_ls/VDDL iso/VDD}", "connect_supply_net VDD_B -pins {iso/VDDB ao/VDDB}"});
        }
        void volts(const std::string &supply, double value)
        {
            le::ext::WriteView view = session.write("volts");
            const le::StaCornerId corner = view.root().get_sta_scenario(scenario)->corner;
            for (const auto id : view.root().get_sta_corner_supply_voltages(corner))
                if (view.root().get_sta_supply_voltage(id)->name == supply)
                {
                    ASSERT_TRUE(view.update_sta_supply_voltage(id, {.voltage = value}));
                    return;
                }
            ASSERT_TRUE(view.create_sta_supply_voltage({.corner = corner, .name = supply, .voltage = value}));
        }

        struct Now
        {
            const le::Root &root;
            const sta::graph::TimingGraph &graph;
            const sta::power::Supplies &supplies;
            std::vector<sta::power::SupplyVoltage> volts;
            std::vector<std::shared_ptr<const sta::power::PowerState>> states;
            const sta::graph::CornerBinding &binding;
            sta::power::ShiftRule rule;
        };
        Found see(const std::function<std::vector<sta::power::SupplyProblem>(const Now &)> &look, bool cells)
        {
            const le::ext::ReadView view = session.read();
            const le::Root &root = view.root();
            const auto &data = *root.get_sta_scenario(scenario);
            const auto supplies = engine->supplies(view);
            const auto graph = engine->graph(view);
            const auto binding = engine->corner_binding(view, data.corner, true);
            EXPECT_TRUE(supplies && graph && binding);
            const auto state = engine->power_state(view, data.mode);
            EXPECT_TRUE(state);
            const Now now{root, **graph, **supplies, sta::power::voltages(root, **supplies, state->get(), data.mode, data.corner), sta::power::PowerState::all(root, *supplies),
                          **binding, sta::power::ShiftRule::of(root, data.mode)};
            Found out;
            for (const auto &one : look(now))
                EXPECT_TRUE(out.emplace(cells ? (*graph)->netlist().instances()[one.index].name : (*graph)->netlist().pin_name(one.index), one.why).second);
            return out;
        }
        Found missing_shifters()
        {
            return see([](const Now &n) { return sta::power::missing_level_shifters(n.graph, n.supplies, n.volts, n.rule); }, false);
        }
        Found wrong_shifters()
        {
            return see([](const Now &n) { return sta::power::wrong_level_shifters(n.root, n.graph, n.supplies, n.volts, n.binding.cells); }, true);
        }
        Found unisolated()
        {
            return see([](const Now &n) { return sta::power::missing_isolation(n.graph, n.supplies, n.states); }, false);
        }
        Found switched()
        {
            return see([](const Now &n) { return sta::power::switched_always_on(n.supplies); }, true);
        }
    };
    std::vector<std::string> names(const Found &found)
    {
        std::vector<std::string> out;
        for (const auto &[name, why] : found)
            out.push_back(name);
        return out;
    }
    using Names = std::vector<std::string>;
}

TEST(VoltageChecks, MissingLevelShifters)
{
    Ways f;
    EXPECT_EQ(f.missing_shifters(), Found{}); // no voltages
    f.volts("VDD_A", 0.72);
    EXPECT_EQ(f.missing_shifters(), Found{}); // of the others
    f.volts("VDD_B", 0.9);
    const Found found = f.missing_shifters();
    // Not the level shifters, with two supplies or one, nor what comes after them; nor the isolation cell, whose data pin is on VDD_S.
    // The ports are on the top domain's VDD_B.
    EXPECT_EQ(names(found), (Names{"from/A", "plain/A"}));
    EXPECT_EQ(found.at("from/A"), "at 0.72 V (VDD_S), driven by d at 0.9 V (VDD_B)");
    EXPECT_EQ(found.at("plain/A"), "at 0.9 V (VDD_B), driven by from/Z at 0.72 V (VDD_S)");
    // Back again.
    f.volts("VDD_B", 0.72);
    EXPECT_EQ(f.missing_shifters(), Found{});
}

TEST(VoltageChecks, OnlyDifferencesTheRuleIsFor)
{
    Ways f;
    f.volts("VDD_A", 0.8);
    f.volts("VDD_B", 0.9);
    const auto missing = [&] { return f.missing_shifters().contains("plain/A"); };
    EXPECT_TRUE(missing());
    f.sdc({"set_level_shifter_strategy -rule high_to_low"});
    EXPECT_FALSE(missing());
    f.sdc({"set_level_shifter_strategy -rule low_to_high"});
    EXPECT_TRUE(missing());
    EXPECT_FALSE(f.missing_shifters().contains("from/A")); // that one goes down
    f.sdc({"set_level_shifter_threshold -voltage 0.1"});
    EXPECT_FALSE(missing()); // not above it
    f.sdc({"set_level_shifter_threshold -voltage 0.09"});
    EXPECT_TRUE(missing());
    // 10 % of the driver's 0.8 V is less than there is, 13 % more; both thresholds have to be passed.
    f.sdc({"set_level_shifter_threshold -voltage 0.09 -percent 10"});
    EXPECT_TRUE(missing());
    f.sdc({"set_level_shifter_threshold -voltage 0.09 -percent 13"});
    EXPECT_FALSE(missing());
    f.sdc({"set_level_shifter_threshold -voltage 0.2 -percent 10"});
    EXPECT_FALSE(missing());
}

// Grounds count too, and voltages that only early analysis has.
TEST(VoltageChecks, GroundsAndEarlyVoltages)
{
    Ways f;
    upf_lines(f, {"create_supply_net VSS_B", "connect_supply_net VSS_B -pins {plain/VSS}"});
    f.volts("VDD_A", 0.9);
    f.volts("VDD_B", 0.9);
    f.volts("VSS", 0);
    f.volts("VSS_B", 0.1);
    EXPECT_EQ(f.missing_shifters(), (Found{{"plain/A", "ground at 0.1 V (VSS_B), driven by from/Z at 0 V (VSS)"}, {"q[0]", "ground at 0 V (VSS), driven by plain/Z at 0.1 V (VSS_B)"}}));

    Ways early;
    early.volts("VDD_B", 0.9);
    early.sdc({"set_voltage 0.9 -min 1.1 -object_list VDD_A"});
    EXPECT_EQ(early.missing_shifters(), (Found{{"from/A", "at 1.1 V (VDD_S), driven by d at 0.9 V (VDD_B)"}, {"plain/A", "at 0.9 V (VDD_B), driven by from/Z at 1.1 V (VDD_S)"}}));
}

TEST(VoltageChecks, WrongLevelShifters)
{
    Ways f;
    f.volts("VDD_A", 0.72);
    f.volts("VDD_B", 0.9);
    EXPECT_EQ(f.wrong_shifters(), Found{});
    // The other direction, for which LSLH_MV_X1's ranges aren't either.
    f.volts("VDD_A", 0.9);
    f.volts("VDD_B", 0.72);
    const Found down = f.wrong_shifters();
    EXPECT_EQ(names(down), (Names{"en_ls", "ls", "one"}));
    EXPECT_EQ(down.at("ls"), "made for low to high, but goes from 0.9 to 0.72 V; its input is at 0.9 V, outside 0.6 to 0.8 V; its output is at 0.72 V, outside 0.8 to 1 V");
    // One with a single supply is given no ranges; its input has its driver's voltage.
    EXPECT_EQ(down.at("one"), "made for low to high, but goes from 0.9 to 0.72 V");
    // Up, but too low.
    f.volts("VDD_A", 0.5);
    f.volts("VDD_B", 0.9);
    const Found low = f.wrong_shifters();
    EXPECT_EQ(names(low), (Names{"en_ls", "ls"}));
    EXPECT_EQ(low.at("ls"), "its input is at 0.5 V, outside 0.6 to 0.8 V");
    // One made for high to low.
    f.volts("VDD_A", 0.72);
    EXPECT_EQ(f.wrong_shifters(), Found{});
    f.swap("one", "LSHL_MV_X1");
    upf_lines(f, {"connect_supply_net VDD_S -pins {one/VDD}", "connect_supply_net VDD_B -pins {one/VDDL}"});
    const Found up = f.wrong_shifters();
    EXPECT_EQ(names(up), (Names{"one"}));
    EXPECT_TRUE(up.at("one").starts_with("made for high to low, but goes from 0.72 to 0.9 V")) << up.at("one");
}

// Its input's supply isn't its driver's.
TEST(VoltageChecks, LevelShifterOnAnotherSupplyThanItsDriver)
{
    Ways f;
    upf_lines(f, {"create_supply_net VDD_C", "connect_supply_net VDD_C -pins {ls/VDDL}"});
    f.volts("VDD_A", 0.72);
    f.volts("VDD_B", 0.9);
    EXPECT_EQ(f.wrong_shifters(), Found{});
    f.volts("VDD_C", 0.65);
    EXPECT_EQ(f.wrong_shifters(), (Found{{"ls", "A is at 0.65 V (VDD_C), driven by from/Z at 0.72 V (VDD_S)"}}));
}

TEST(VoltageChecks, MissingIsolation)
{
    Ways f;
    EXPECT_EQ(f.unisolated(), Found{}); // no power states
    upf_lines(f, {"add_port_state VDD_B -state {on 0.9} -state {off off}", "add_port_state VDD_A -state {on 0.72} -state {off off}", "create_pst t -supplies {VDD_A VDD_B}",
                  "add_pst_state run -pst t -state {on on}"});
    EXPECT_EQ(f.unisolated(), Found{}); // both on
    upf_lines(f, {"add_pst_state down -pst t -state {off off}", "add_pst_state other -pst t -state {on off}"});
    EXPECT_EQ(f.unisolated(), Found{}); // the driver never off alone
    upf_lines(f, {"add_pst_state sleep -pst t -state {off on}"});
    const Found found = f.unisolated();
    // A level shifter alone isolates nothing: what is after it counts.
    EXPECT_EQ(names(found), (Names{"after_ls/A", "plain/A"}));
    EXPECT_EQ(found.at("plain/A"), "on (VDD_B) in t.sleep, where from/Z is off (VDD_S)");
    EXPECT_EQ(found.at("after_ls/A"), "on (VDD_B) in t.sleep, where from/Z is off (VDD_S)");
    // An isolation cell that is off itself.
    upf_lines(f, {"connect_supply_net VDD_S -pins {one_iso/VDD}"});
    EXPECT_EQ(names(f.unisolated()), (Names{"after_ls/A", "plain/A", "q[4]"}));
    // What it drives goes off with it.
    upf_lines(f, {"create_supply_set SS_S -function {power VDD_S} -function {ground VSS}", "set_port_attributes -ports {q[4]} -receiver_supply SS_S"});
    EXPECT_EQ(names(f.unisolated()), (Names{"after_ls/A", "plain/A"}));
}

// States of one supply set count only while none says both.
TEST(VoltageChecks, IsolationByStatesOfOneSupply)
{
    Ways f;
    upf_lines(f, {"create_supply_set SS_S -function {power VDD_S} -function {ground VSS}", "add_power_state -supply SS_S -state {OFF -supply_expr {power == OFF}}"});
    EXPECT_EQ(names(f.unisolated()), (Names{"after_ls/A", "plain/A"}));
    upf_lines(f, {"add_port_state VDD_B -state {on 0.9} -state {off off}", "add_port_state VDD_S -state {on 0.72} -state {off off}", "create_pst t -supplies {VDD_S VDD_B}",
                  "add_pst_state run -pst t -state {on on}", "add_pst_state down -pst t -state {off off}"});
    EXPECT_EQ(f.unisolated(), Found{});
}

TEST(VoltageChecks, AlwaysOnCellsOnSwitchedSupplies)
{
    Ways f;
    EXPECT_EQ(f.switched(), Found{});
    upf_lines(f, {"connect_supply_net VDD_S -pins {ao/VDD}"}); // not the one that keeps it on
    EXPECT_EQ(f.switched(), Found{});
    Ways other;
    other.swap("ao", "AOBUF_X1");
    EXPECT_EQ(other.switched(), Found{});
    upf_lines(other, {"connect_supply_net VDD_S -pins {ao/VDD}"});
    EXPECT_EQ(other.switched(), (Found{{"ao", "VDD is on VDD_S, which a power switch feeds"}}));
}

TEST(VoltageChecks, InTheAudit)
{
    Ways f;
    const std::vector<std::string> args{"-only", "level_shifter_missing level_shifter_wrong isolation_missing always_on_switched"};
    EXPECT_TRUE(f.body(sta::report::audit, args).starts_with("Summary\n==================================\nFound   What\n==================================\n"
                                                            "0       level_shifter_missing     pins at another voltage than their driver, without a level shifter\n"))
        << f.body(sta::report::audit, args);
    f.volts("VDD_A", 0.9);
    f.volts("VDD_B", 0.72);
    upf_lines(f, {"add_port_state VDD_B -state {on 0.9}", "add_port_state VDD_A -state {off off}", "create_pst t -supplies {VDD_A VDD_B}", "add_pst_state sleep -pst t -state {off on}",
                  "connect_supply_net VDD_S -pins {ao/VDD}"});
    f.swap("ao", "AOBUF_X1");
    const std::string text = f.body(sta::report::audit, args);
    for (const char *row : {"\n4       level_shifter_missing", "\n3       level_shifter_wrong", "\n3       isolation_missing", "\n1       always_on_switched"})
        EXPECT_TRUE(text.contains(row)) << row << "\n" << text;
}

// Power pins connected in the netlist, against the power intent.
TEST(VoltageChecks, SupplyMismatch)
{
    Ways f;
    const auto mismatched = [&] { return f.see([](const Ways::Now &n) { return sta::power::mismatched_supplies(n.supplies); }, true); };
    const auto wire = [&](const char *cell, const char *pin, const char *net)
    {
        le::ext::WriteView view = f.session.write("wire");
        if (!view.root().get_net_by_name(f.schematic, net).valid())
        {
            ASSERT_TRUE(view.create_net({.schematic = f.schematic, .name = net}));
        }
        f.connect(view, cell, pin, net);
    };
    EXPECT_EQ(mismatched(), Found{});
    // `from` is on VDD_S by a connection, `plain` on VDD_B as its domain.
    wire("from", "VDD", "VDD_S");
    wire("plain", "VDD", "VDD_B");
    EXPECT_EQ(mismatched(), Found{});
    wire("from", "VDD", "VDD_A");
    wire("plain", "VDD", "VDD_A");
    const Found both{{"from", "VDD has VDD_S from the power intent; the netlist connects VDD_A"}, {"plain", "VDD has VDD_A from the netlist; the primary supply of its domain PD is VDD_B"}};
    EXPECT_EQ(mismatched(), both);
    // Two pins of one cell are two findings; the audit has them in a row each.
    wire("from", "VSS", "VDD_A");
    {
        const le::ext::ReadView view = f.session.read();
        EXPECT_EQ(sta::power::mismatched_supplies(**f.engine->supplies(view)).size(), 3u);
    }
    EXPECT_TRUE(f.body(sta::report::audit, {"-only", "supply_mismatch"}).contains("\n3       supply_mismatch"));
    f.undo();
    EXPECT_EQ(mismatched(), both);
    // A net that the power intent doesn't have.
    wire("plain", "VDD", "other");
    EXPECT_EQ(names(mismatched()), (Names{"from"}));
    f.undo();
    EXPECT_EQ(mismatched(), both);
    // Pins that often are elsewhere: only where a connection names them.
    wire("ao", "VDDB", "VDD_A");   // named
    wire("one", "VDD", "VDD_A");   // a level shifter
    wire("one_iso", "VDD", "VDD_A");
    f.swap("after_ls", "AOBUF_X1");
    wire("after_ls", "VDD", "VDD_A"); // always on, with one supply
    EXPECT_EQ(names(mismatched()), (Names{"ao", "from", "plain"}));
    // A cell with a backup pin has its other one as its domain.
    wire("ao", "VDDB", "VDD_B");
    wire("ao", "VDD", "VDD_A");
    EXPECT_EQ(mismatched().at("ao"), "VDD has VDD_A from the netlist; the primary supply of its domain PD is VDD_B");
}

// Supplies are kept until something they depend on changes.
TEST(VoltageChecks, SupplyMismatchFollowsEachDependency)
{
    Ways f;
    const auto mismatched = [&] { return names(f.see([](const Ways::Now &n) { return sta::power::mismatched_supplies(n.supplies); }, true)); };
    {
        le::ext::WriteView view = f.session.write("wire");
        ASSERT_TRUE(view.create_net({.schematic = f.schematic, .name = "VDD_A"}));
    }
    EXPECT_EQ(mismatched(), Names{});
    // The netlist's connection.
    {
        le::ext::WriteView view = f.session.write("wire");
        f.connect(view, "plain", "VDD", "VDD_A");
    }
    EXPECT_EQ(mismatched(), (Names{"plain"}));
    // The leaf's cell: an always-on one, and back.
    f.swap("plain", "AOBUF_X1");
    EXPECT_EQ(mismatched(), Names{});
    f.undo();
    EXPECT_EQ(mismatched(), (Names{"plain"}));
    // A connection of the power intent that agrees.
    upf_lines(f, {"connect_supply_net VDD_A -pins {plain/VDD}"});
    EXPECT_EQ(mismatched(), Names{});
    f.undo();
    EXPECT_EQ(mismatched(), (Names{"plain"}));
    // Its domain.
    upf_lines(f, {"create_power_domain PD_P -elements {plain}", "set_domain_supply_net PD_P -primary_power_net VDD_A -primary_ground_net VSS"});
    EXPECT_EQ(mismatched(), Names{});
    f.undo();
    EXPECT_EQ(mismatched(), (Names{"plain"}));
}
