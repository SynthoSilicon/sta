// SPICE decks of a design with several supplies (plan §5.16.3): a source for each, with the
// scenario's voltage, and nets between two voltages.

#include "spice_fixture.hpp"

#include "model/mode.hpp"
#include "model/voltage_model.hpp"
#include "results/voltage_models.hpp"
#include "upf_lines.hpp"
#include "voltage_library.hpp"

#include <cmath>

namespace
{
    // u1 and off are on VDD_A, the rest on VDD_B; off's supply comes from a switch.
    const char *const two_supplies = R"(
module supplied (d, q);
  input d;
  output q;
  wire n, m, x;
  INV_X1 u1 (.A(d), .Z(n));
  INV_X1 u2 (.A(n), .Z(m));
  BUF_X1 off (.A(n), .Z(x));
  INV_X1 u3 (.A(m), .Z(q));
endmodule
)";

    struct Supplied : Spiced
    {
        Supplied() : Spiced("supplied", two_supplies, {library_at("v72", 0.72, 2), library_at("v80", 0.8, 1.5)})
        {
            sdc({"create_clock -name c -period 5", "set_input_transition 0.05 [get_ports d]", "set_input_delay 0 -clock c [get_ports d]", "set_output_delay 0 -clock c [get_ports q]"});
            wire("n", {"u1/Z", "u2/A", "off/A"}, 500, 2 * ff);
            upf_lines(*this, {"create_power_domain PD -include_scope", "create_supply_net VDD_A", "create_supply_net VDD_B", "create_supply_net VDD_S", "create_supply_net VSS",
                              "set_domain_supply_net PD -primary_power_net VDD_B -primary_ground_net VSS", "connect_supply_net VDD_A -pins {u1/VDD}", "connect_supply_net VDD_S -pins {off/VDD}",
                              "add_port_state VDD_S -state {on 0.9} -state {off off}", "create_pst t -supplies {VDD_S}", "add_pst_state all -pst t -state {on}", "add_pst_state sleep -pst t -state {off}"});
        }
        void volts(const std::string &supply, double value)
        {
            le::ext::WriteView view = session.write("volts");
            for (const auto id : view.root().get_sta_corner_supply_voltages(corner))
                if (view.root().get_sta_supply_voltage(id)->name == supply)
                {
                    ASSERT_TRUE(view.update_sta_supply_voltage(id, {.voltage = value}));
                    return;
                }
            ASSERT_TRUE(view.create_sta_supply_voltage({.corner = corner, .name = supply, .voltage = value}));
        }
        void state(const char *name) { ASSERT_TRUE(session.write("state").update_sta_mode(mode, {.power_state = name})); }
    };

    // Each supply's voltage, by its node.
    std::map<std::string, double> sources(const sta::Result<Deck> &deck)
    {
        std::map<std::string, double> out;
        std::istringstream lines(deck ? deck->text : "");
        for (std::string line; std::getline(lines, line);)
            if (line.starts_with(".param v_"))
                out[line.substr(9, line.find('=') - 9)] = std::stod(line.substr(line.find('=') + 1));
        return out;
    }
    using Sources = std::map<std::string, double>;
    // The line that places a cell.
    std::string cell(const sta::Result<Deck> &deck, const std::string &name)
    {
        const std::size_t at = deck ? deck->text.find("\nX" + name + " ") : std::string::npos;
        return at == std::string::npos ? "" : deck->text.substr(at + 1, deck->text.find('\n', at + 1) - at - 1);
    }
}

TEST(SpiceSupplies, OneSourceForEach)
{
    Supplied f;
    f.volts("VDD_A", 0.72);
    f.volts("VDD_B", 0.9);
    const auto deck = f.deck(f.path("d", "q"), "p1_path");
    ASSERT_TRUE(deck) << why(deck);
    // VDD_S isn't given a voltage: its cell has the library's, by the library's name.
    EXPECT_EQ(sources(deck), (Sources{{"VDD_A", 0.72}, {"VDD_B", 0.9}, {"VDD", 0.9}, {"VSS", 0}}));
    EXPECT_TRUE(cell(deck, "u1").contains(" VDD_A VSS INV_X1")) << deck->text;
    EXPECT_TRUE(cell(deck, "u2").contains(" VDD_B VSS INV_X1")) << deck->text;
    // Each pin is measured at half its own supply: u1's output, then u2's input.
    EXPECT_TRUE(deck->text.contains("VAL=0.36 ")) << deck->text;
    EXPECT_TRUE(deck->text.contains("VAL=0.45 ")) << deck->text;
    // The expected values are STA's, between the voltages too.
    {
        const le::ext::ReadView view = f.session.read();
        const auto delays = *f.engine->delay_calc(view, f.scenario);
        EXPECT_TRUE(delays->binding(late).crossings);
    }
    // Two supplies with the same voltage are two sources still.
    f.volts("VDD_A", 0.9);
    EXPECT_EQ(sources(f.deck(f.path("d", "q"), "p1_path")), (Sources{{"VDD_A", 0.9}, {"VDD_B", 0.9}, {"VDD", 0.9}, {"VSS", 0}}));
}

TEST(SpiceSupplies, SwitchedOff)
{
    Supplied f;
    f.volts("VDD_A", 0.72);
    f.volts("VDD_B", 0.9);
    f.volts("VDD_S", 0.9);
    f.state("t.all");
    EXPECT_EQ(sources(f.deck(f.path("d", "q"), "p1_path")).at("VDD_S"), 0.9);
    f.state("t.sleep");
    const auto deck = f.deck(f.path("d", "q"), "p1_path");
    EXPECT_EQ(sources(deck), (Sources{{"VDD_A", 0.72}, {"VDD_B", 0.9}, {"VDD_S", 0}, {"VSS", 0}}));
    EXPECT_TRUE(cell(deck, "off").contains(" VDD_S VSS BUF_X1")) << deck->text;
}

// Early and late analysis have voltages of their own.
TEST(SpiceSupplies, EarlyAndLate)
{
    Supplied f;
    f.sdc({"set_voltage 0.72 -min 0.8 -object_list VDD_A", "set_voltage 0.9 -min 0.9 -object_list VDD_B"});
    EXPECT_EQ(sources(f.deck(f.path("d", "q", true), "p1_path")).at("VDD_A"), 0.72);
    EXPECT_EQ(sources(f.deck(f.path("d", "q", false), "p1_path")).at("VDD_A"), 0.8);
}

// An interpolated cell is simulated at its own voltage.
TEST(SpiceSupplies, BetweenTwoLibraries)
{
    Supplied f;
    f.volts("VDD_A", 0.76);
    f.volts("VDD_B", 0.9);
    const std::vector<std::string> args{"-libraries", "v72 v80 sta_tt_0p9v", "-cells", "*"};
    const auto done = sta::results::analyze_voltage_scaling(f.ctx, *f.engine, args);
    ASSERT_TRUE(done) << done.error().text;
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "voltage_scaling", "interpolate"));
    }
    const auto deck = f.deck(f.path("d", "q"), "p1_path");
    ASSERT_TRUE(deck) << why(deck);
    EXPECT_EQ(sources(deck).at("VDD_A"), 0.76);
    EXPECT_TRUE(deck->text.contains("VAL=0.38 ")) << deck->text;
}

// A cell with two supplies, between a cell on each.
TEST(SpiceSupplies, LevelShifter)
{
    Spiced f("shifted", R"(
module LSLH_MV_X1 (A, Z); input A; output Z; endmodule
module shifted (d, q);
  input d;
  output q;
  wire n, m;
  INV_X1 u1 (.A(d), .Z(n));
  LSLH_MV_X1 ls (.A(n), .Z(m));
  INV_X1 u2 (.A(m), .Z(q));
endmodule
)",
             {library_at("v70", 0.7, 2), file_text(liberty_data_dir / "sta_tt_0p9v_mv.lib")});
    f.sdc({"create_clock -name c -period 5", "set_input_transition 0.05 [get_ports d]", "set_input_delay 0 -clock c [get_ports d]", "set_output_delay 0 -clock c [get_ports q]"});
    upf_lines(f, {"create_power_domain PD -include_scope", "create_supply_net VDD_A", "create_supply_net VDD_B", "create_supply_net VSS",
                  "set_domain_supply_net PD -primary_power_net VDD_B -primary_ground_net VSS", "connect_supply_net VDD_A -pins {u1/VDD ls/VDDL}", "connect_supply_net VDD_B -pins {ls/VDD}"});
    {
        le::ext::WriteView view = f.session.write("volts");
        ASSERT_TRUE(view.create_sta_supply_voltage({.corner = f.corner, .name = "VDD_A", .voltage = 0.7}));
        ASSERT_TRUE(view.create_sta_supply_voltage({.corner = f.corner, .name = "VDD_B", .voltage = 0.9}));
    }
    const auto deck = f.deck(f.path("d", "q"), "p1_path");
    ASSERT_TRUE(deck) << why(deck);
    EXPECT_EQ(sources(deck), (Sources{{"VDD_A", 0.7}, {"VDD_B", 0.9}, {"VSS", 0}}));
    EXPECT_TRUE(cell(deck, "ls").contains(" VDD_A VDD_B VSS LSLH_MV_X1")) << deck->text;
    if (!has_ngspice())
        GTEST_SKIP() << "ngspice isn't installed";
    const auto measured = simulate({{"shifted", deck->text}});
    for (const Quantity &q : deck->quantities)
        EXPECT_TRUE(measured[0].contains(q.name)) << q.name << "\n" << deck->text;
}

// The simulator finds every pin's crossing: the nets between two voltages too.
TEST(SpiceSupplies, NgspiceMeasuresBetweenVoltages)
{
    Supplied f;
    f.volts("VDD_B", 0.9);
    f.volts("VDD_S", 0.9);
    std::vector<std::pair<std::string, std::string>> texts;
    std::vector<Quantities> wanted;
    for (const double volts : {0.9, 0.8, 0.72})
    {
        f.volts("VDD_A", volts);
        const auto deck = f.deck(f.path("d", "q"), "p1_path");
        ASSERT_TRUE(deck) << why(deck);
        texts.emplace_back(std::format("v{:.0f}", volts * 100), deck->text);
        wanted.push_back(deck->quantities);
        // 80 % of 0.9 V is all that 0.72 V gets to.
        EXPECT_EQ(std::ranges::any_of(deck->quantities, [](const Quantity &q) { return q.kind == Quantity::Kind::slew && q.to == "u2/A"; }), volts > 0.72);
        EXPECT_TRUE(std::ranges::any_of(deck->quantities, [](const Quantity &q) { return q.kind == Quantity::Kind::slew && q.to == "u2/Z"; }));
    }
    if (!has_ngspice())
        GTEST_SKIP() << "ngspice isn't installed";
    const auto measured = simulate(texts);
    // From u1's output to u2's input: how much later or earlier it is than with one voltage, by both.
    const auto net = [&](std::size_t i, bool simulated)
    {
        for (const Quantity &q : wanted[i])
            if (q.kind == Quantity::Kind::delay && q.from == "u1/Z" && q.to == "u2/A")
            {
                EXPECT_TRUE(measured[i].contains(q.name)) << texts[i].second;
                return simulated ? measured[i].at(q.name) : q.value;
            }
        ADD_FAILURE() << "no such net";
        return 0.0;
    };
    for (std::size_t i = 0; i < texts.size(); ++i)
    {
        std::cout << texts[i].first << ": net delay " << net(i, true) / ps << " ps, STA " << net(i, false) / ps << " ps\n";
        for (const Quantity &q : wanted[i])
            EXPECT_TRUE(measured[i].contains(q.name)) << texts[i].first << " " << q.name;
    }
    for (std::size_t i = 1; i < texts.size(); ++i)
    {
        // They have to agree on whether the lower voltage makes it later.
        const double simulated = net(i, true) - net(0, true), calculated = net(i, false) - net(0, false);
        EXPECT_GT(simulated * calculated, 0) << texts[i].first;
    }
}
