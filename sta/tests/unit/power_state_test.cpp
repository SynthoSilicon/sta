// Supplies that are on or off in a mode's power state, and their voltages (plan §5.11.3).

#include "report/audit.hpp"
#include "report/constraints.hpp"
#include "report/supplies.hpp"
#include "report_fixture.hpp"
#include "search/mode_arcs.hpp"
#include "upf/voltages.hpp"
#include "upf_lines.hpp"
#include "voltage_library.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace
{
    using sta::netlist::Index;
    using sta::netlist::none;
    using Status = sta::power::SupplyState::Status;
    using Origin = sta::power::SupplyVoltage::Origin;

    const auto &intent = sta::test::mv_intent;

    struct Powered : sta::test::TextReports
    {
        // With a library for each voltage of the power states, all equally fast.
        explicit Powered(const std::vector<std::string_view> &more = {})
            : TextReports("mv", {}, {sta::test::library_at("v70", 0.7, 1), sta::test::library_at("v72", 0.72, 1), sta::test::library_at("v95", 0.95, 1)})
        {
            sdc({"create_clock -name CLK -period 10 [get_ports clk]", "set_input_delay 0 -clock CLK [get_ports d]", "set_output_delay 0 -clock CLK [get_ports out]"});
            sta::test::upf_lines(*this, intent);
            if (!more.empty())
                sta::test::upf_lines(*this, more);
        }
        void state(const std::string &name)
        {
            le::ext::WriteView view = session.write("state");
            ASSERT_TRUE(view.update_sta_mode(mode, {.power_state = name}));
        }
        // "ID" of the error, or "".
        std::string error()
        {
            const le::ext::ReadView view = session.read();
            const auto made = engine->power_state(view, mode);
            return made ? "" : made.error().id;
        }
        Status status(const std::string &supply)
        {
            const le::ext::ReadView view = session.read();
            const auto made = engine->power_state(view, mode);
            EXPECT_TRUE(made && *made) << (made ? "no state" : made.error().text);
            if (!made || !*made)
                return Status::unknown;
            const Index at = (*made)->supplies()->find(supply);
            EXPECT_NE(at, none) << supply;
            return (*made)->of(at).status;
        }
        // "early late origin", with "<supply" where it is another's.
        std::string volts(const std::string &supply)
        {
            const le::ext::ReadView view = session.read();
            const auto made = engine->power_state(view, mode);
            const auto supplies = engine->supplies(view);
            EXPECT_TRUE(made && supplies);
            const auto all = sta::power::voltages(view.root(), **supplies, made->get(), mode, view.root().get_sta_scenario(scenario)->corner, &messages);
            const auto &one = all[(*supplies)->find(supply)];
            if (!one.volts[0] || !one.volts[1])
                return "-";
            return std::format("{:g} {:g} {}{}", *one.volts[0], *one.volts[1], one.origin == Origin::corner ? "corner" : one.origin == Origin::sdc ? "sdc" : "state",
                               one.from == none ? "" : " <" + std::string((*supplies)->name(one.from)));
        }
        void corner_volts(const std::string &supply, double volts)
        {
            le::ext::WriteView view = session.write("corner");
            ASSERT_TRUE(view.create_sta_supply_voltage({.corner = view.root().get_sta_scenario(scenario)->corner, .name = supply, .voltage = volts}));
        }
        // Setup slack by endpoint.
        std::map<std::string, double> setups()
        {
            std::map<std::string, double> out;
            const auto &s = slacks();
            const auto &graph = s.arrivals().graph();
            for (const auto &e : s.endpoints())
                if (e.mm == 1)
                    out[graph.netlist().pin_name(graph.vertices()[e.endpoint].pin)] = e.slack;
            return out;
        }
        std::optional<bool> constant(const std::string &pin)
        {
            const le::ext::ReadView view = session.read();
            const auto made = engine->mode_graph(view, mode);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            const auto &graph = *made->graph;
            return made->arcs->value(graph.vertex(graph.netlist().find_pin(pin), false));
        }
    };
}

TEST(PowerState, OfDomainsAndSupplySets)
{
    Powered f;
    {
        const le::ext::ReadView view = f.session.read();
        EXPECT_EQ(*f.engine->power_state(view, f.mode), nullptr);
    }
    f.state("PD_CORE.RUN");
    EXPECT_EQ(f.status("VDD_AON"), Status::on);
    EXPECT_EQ(f.status("VDD_SW"), Status::on);
    EXPECT_EQ(f.volts("VDD_SW"), "0.72 0.72 state");
    EXPECT_EQ(f.volts("VSS"), "0 0 state");
    f.state("SLEEP"); // the only one called that
    EXPECT_EQ(f.status("VDD_SW"), Status::off);
    EXPECT_EQ(f.volts("VDD_SW"), "-");
    EXPECT_EQ(f.status("VDD_CORE"), Status::unknown);
    EXPECT_EQ(f.volts("VDD_AON"), "0.9 0.9 state");
}

TEST(PowerState, OfATable)
{
    Powered f;
    f.state("modes.fast");
    EXPECT_EQ(f.volts("VDD_AON"), "0.95 0.95 state");
    // The switched supply has its input's.
    EXPECT_EQ(f.volts("VDD_SW"), "0.7 0.7 state <VDD_CORE");
    f.state("modes.sleep");
    EXPECT_EQ(f.status("VDD_CORE"), Status::off);
    EXPECT_EQ(f.status("VDD_SW"), Status::off) << "its switch has nothing to pass on";
    EXPECT_EQ(f.volts("VDD_AON"), "0.85 0.85 state");
    f.state("modes.range");
    EXPECT_EQ(f.volts("VDD_AON"), "1.1 0.8 state") << "a range without a nominal voltage";
    f.state("modes.any");
    EXPECT_EQ(f.status("VDD_AON"), Status::unknown);
}

TEST(PowerState, NamesThatDontWork)
{
    Powered f({"add_power_state -domain PD_AON -state {RUN -logic_expr {SS_AON == ON}}", "add_power_state -domain PD_AON -state {BOTH -logic_expr {SS_CORE == ON && PD_CORE == SLEEP}}"});
    f.state("nope");
    EXPECT_EQ(f.error(), "STA-UPF-010");
    f.state("RUN"); // two are called that
    EXPECT_EQ(f.error(), "STA-UPF-010");
    f.state("PD_AON.BOTH");
    EXPECT_EQ(f.error(), "STA-UPF-011");
    // Timing stops there, rather than going on without the state.
    {
        const le::ext::ReadView view = f.session.read();
        const auto made = f.engine->slacks(view, f.scenario);
        ASSERT_FALSE(made);
        EXPECT_EQ(made.error().id, "STA-UPF-011");
    }
    f.state("PD_AON.RUN");
    EXPECT_EQ(f.error(), "");

    sta::test::TextReports plain("mv");
    ASSERT_TRUE(plain.session.write("state").update_sta_mode(plain.mode, {.power_state = "RUN"}));
    const le::ext::ReadView view = plain.session.read();
    const auto made = plain.engine->power_state(view, plain.mode);
    ASSERT_FALSE(made);
    EXPECT_EQ(made.error().id, "STA-UPF-010");
}

TEST(PowerState, VoltagesInTheirOrder)
{
    Powered f;
    EXPECT_EQ(f.volts("VDD_AON"), "-");
    f.state("PD_CORE.RUN");
    EXPECT_EQ(f.volts("VDD_AON"), "0.9 0.9 state");
    f.sdc({"set_voltage 0.81 -min 0.99"}); // the design's
    EXPECT_EQ(f.volts("VDD_AON"), "0.99 0.81 sdc");
    EXPECT_EQ(f.volts("VSS"), "0 0 state") << "not of a ground";
    f.sdc({"set_voltage 0.8 -object_list VDD_AON"});
    EXPECT_EQ(f.volts("VDD_AON"), "0.8 0.8 sdc");
    EXPECT_EQ(f.volts("VDD_SW"), "0.99 0.81 sdc");
    f.corner_volts("VDD_AON", 0.75);
    EXPECT_EQ(f.volts("VDD_AON"), "0.75 0.75 corner");
    EXPECT_EQ(f.volts("SS_AON.power"), "0.75 0.75 corner") << "another name of it";
    f.undo(3);
    EXPECT_EQ(f.volts("VDD_AON"), "0.9 0.9 state");
}

TEST(PowerState, SwitchedSuppliesFollowTheirInput)
{
    Powered f;
    f.state("PD_CORE.RUN");
    ASSERT_EQ(f.volts("VDD_SW"), "0.72 0.72 state");
    f.corner_volts("VDD_CORE", 0.65);
    EXPECT_EQ(f.volts("VDD_SW"), "0.65 0.65 corner <VDD_CORE") << "the state's was nominal";
    f.sdc({"set_voltage 0.9"}); // for the design, so it says less than the input's own
    EXPECT_EQ(f.volts("VDD_SW"), "0.65 0.65 corner <VDD_CORE");
    f.corner_volts("VDD_SW", 0.64);
    EXPECT_EQ(f.volts("VDD_SW"), "0.64 0.64 corner");
    f.state("PD_CORE.SLEEP");
    EXPECT_EQ(f.volts("VDD_SW"), "-") << "off, whatever its voltage would be";
}

TEST(PowerState, SaysWhichNameIsNoSupply)
{
    Powered f;
    f.corner_volts("VDD_X", 1);
    f.volts("VDD_AON");
    EXPECT_EQ(f.messages.count("STA-UPF-012")->count, 1u);
}

TEST(PowerState, NothingIsTimedWhereSuppliesAreOff)
{
    Powered f;
    const auto all = f.setups();
    for (const char *pin : {"u_core/r1/D", "r_out/D", "out"})
        ASSERT_TRUE(all.contains(pin)) << pin;
    f.state("PD_CORE.RUN");
    EXPECT_EQ(f.setups(), all) << "the libraries are alike";
    f.state("PD_CORE.SLEEP");
    const auto left = f.setups();
    EXPECT_FALSE(left.contains("u_core/r1/D")); // no endpoint
    EXPECT_FALSE(left.contains("r_out/D"));     // from the core only
    ASSERT_TRUE(left.contains("out"));
    EXPECT_EQ(left.at("out"), all.at("out"));
    f.undo();
    EXPECT_EQ(f.setups(), all);
}

TEST(PowerState, IsolationCellsHoldTheirOutput)
{
    Powered f;
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), std::nullopt);
    f.state("PD_CORE.RUN");
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), std::nullopt);
    f.state("PD_CORE.SLEEP");
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), true);
    EXPECT_EQ(f.constant("r_out/D"), false) << "through the buffer behind it";
    EXPECT_EQ(f.constant("u_core/r1/D"), std::nullopt) << "off isn't a value";
    // The user's own case goes first.
    f.sdc({"set_case_analysis 0 [get_pins u_aon/u_iso/ISO]"});
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), false);
    EXPECT_EQ(f.constant("r_out/D"), std::nullopt);
}

// A constant that gets to the enable from elsewhere goes first too.
TEST(PowerState, WhatDrivesAnIsolationEnableDecides)
{
    Powered f;
    f.state("PD_CORE.SLEEP");
    ASSERT_EQ(f.constant("u_aon/u_iso/ISO"), true);
    f.sdc({"set_case_analysis 0 [get_ports iso_en]"});
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), false);
    EXPECT_EQ(f.constant("r_out/D"), std::nullopt) << "nothing holds it";
    EXPECT_FALSE(f.text(sta::report::constants).contains("isolation in the power state"));
    EXPECT_FALSE(f.setups().contains("r_out/D")) << "what drives it is still off";
    f.undo();
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), true);
    EXPECT_EQ(f.constant("r_out/D"), false);
    // One that isolates as well.
    f.sdc({"set_case_analysis 1 [get_ports iso_en]"});
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), true);
    EXPECT_EQ(f.constant("r_out/D"), false);
    // Not a constant: a transition only.
    f.undo();
    f.sdc({"set_case_analysis rising [get_ports iso_en]"});
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), true);
    // The state's isolation is back with the core on and off again.
    f.undo();
    f.state("PD_CORE.RUN");
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), std::nullopt);
    f.state("PD_CORE.SLEEP");
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), true);
}

// Through a gate, and from a tie cell.
TEST(PowerState, AConstantGetsToAnIsolationEnable)
{
    sta::test::TextReports f("ways", R"(
module core_blk (d, q);
  input d;
  output q;
  BUF_X1 b (.A(d), .Z(q));
endmodule
module ways (d, iso_en, q);
  input d, iso_en;
  output [1:0] q;
  wire n, low, en_b;
  core_blk u_core (.d(d), .q(n));
  INV_X1 u_inv (.A(iso_en), .Z(en_b));
  ISO_X1 gated (.A(n), .ISO(en_b), .Z(q[0]));
  TIELO_X1 u_tie (.Z(low));
  ISO_X1 tied (.A(n), .ISO(low), .Z(q[1]));
endmodule
)");
    sta::test::upf_lines(f, intent);
    ASSERT_TRUE(f.session.write("state").update_sta_mode(f.mode, {.power_state = "PD_CORE.SLEEP"}));
    const auto constant = [&] { return f.text(sta::report::constants); };
    const auto isolates = [&](const char *cell) { return std::regex_search(constant(), std::regex(std::format("1 +PD_CORE.SLEEP +{}/ISO", cell))); };
    EXPECT_TRUE(isolates("gated")) << constant();
    EXPECT_FALSE(isolates("tied")) << constant();
    f.sdc({"set_case_analysis 1 [get_ports iso_en]"});
    EXPECT_FALSE(isolates("gated")) << constant();
}

TEST(PowerState, TheAuditLeavesOutWhatIsOff)
{
    // Without I/O delays; the output is of the core's supply.
    sta::test::TextReports f("mv");
    f.sdc({"create_clock -name CLK -period 10 [get_ports clk]"});
    sta::test::upf_lines(f, intent);
    sta::test::upf_lines(f, {"set_port_attributes -ports {d} -driver_supply SS_CORE", "set_port_attributes -ports {out} -receiver_supply SS_CORE"});
    const auto audit = [&] { return f.text(sta::report::audit, {"-only", "input_without_delay output_without_delay clock_missing"}); };
    const std::string all = audit();
    for (const char *port : {"\n *d *\n", "\n *out *\n"})
        EXPECT_TRUE(std::regex_search(all, std::regex(port))) << all;
    ASSERT_TRUE(f.session.write("state").update_sta_mode(f.mode, {.power_state = "PD_CORE.SLEEP"}));
    const std::string left = audit();
    for (const char *port : {"\n *d *\n", "\n *out *\n"})
        EXPECT_FALSE(std::regex_search(left, std::regex(port))) << left;
}

TEST(PowerState, CutsAreExplained)
{
    Powered f;
    EXPECT_EQ(f.text(sta::report::cut_arcs).find("  off "), std::string::npos) << "no power state";
    f.state("PD_CORE.SLEEP");
    const std::string cuts = f.text(sta::report::cut_arcs, {"-reasons", "off"});
    EXPECT_NE(cuts.find("u_core/b1/A -> Z"), std::string::npos) << cuts;
    const std::string constants = f.text(sta::report::constants);
    EXPECT_NE(constants.find("isolation in the power state"), std::string::npos) << constants;
    EXPECT_NE(constants.find("u_aon/u_iso/ISO"), std::string::npos) << constants;
    const std::string volts = f.text(sta::report::voltages);
    EXPECT_NE(volts.find("in power state PD_CORE.SLEEP"), std::string::npos) << volts;
    EXPECT_NE(volts.find("off"), std::string::npos) << volts;
}

TEST(PowerState, FollowsEachThingItDependsOn)
{
    // One edit of each kind, and what it changes in the kept state.
    struct Case
    {
        const char *state, *line, *supply, *after;
    };
    for (const Case &c : {Case{"SS_AON.ON", "add_power_state -supply SS_AON -update -state {ON -supply_expr {power == {FULL_ON 0.9} && ground == {FULL_ON 0} && nwell == {FULL_ON 1.1}}}", "SS_AON.nwell", "1.1 1.1 state"},
                          Case{"modes.fast", "create_power_switch S2 -domain PD_AON -input_supply_port {i VDD_AON} -output_supply_port {o VNEW}", "VNEW", "0.95 0.95 state <VDD_AON"}})
    {
        Powered f({"create_supply_net VNEW", "create_supply_set SS_AON -update -function {nwell VNEW}"});
        f.state(c.state);
        ASSERT_EQ(f.volts(c.supply), "-") << c.line;
        sta::test::upf_lines(f, {c.line});
        EXPECT_EQ(f.volts(c.supply), c.after) << c.line;
        f.undo();
        EXPECT_EQ(f.volts(c.supply), "-") << c.line;
    }
    // The state's name, the netlist and the strategies, in the timing itself.
    Powered f;
    f.state("PD_CORE.SLEEP");
    ASSERT_EQ(f.constant("u_aon/u_iso/ISO"), true);
    {
        le::ext::WriteView view = f.session.write("delete");
        const le::Root &root = view.root();
        const auto strategies = root.get_upf_power_domain_isolations(root.get_upf_power_domain_by_name("PD_CORE"));
        ASSERT_EQ(strategies.size(), 1u);
        ASSERT_TRUE(view.delete_upf_power_intent(root.get_upf_power_intent_ids().front()));
    }
    EXPECT_EQ(f.error(), "STA-UPF-010");
    f.undo();
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), true);
    f.state("");
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), std::nullopt);
}

TEST(PowerState, TimingFollowsEachPartOfTheState)
{
    using le::ext::WriteView;
    struct Case
    {
        const char *what, *state;
        void (*edit)(Powered &, WriteView &);
    };
    // Each switches the core off, which has an endpoint, by one kind of object.
    for (const Case &c : {Case{"a port state", "modes.fast",
                               [](Powered &, WriteView &view)
                               {
                                   const le::Root &root = view.root();
                                   for (const auto id : root.get_upf_power_intent_supply_states(root.get_upf_power_intent_ids().front()))
                                       if (root.get_upf_supply_state(id)->state == "nominal")
                                       {
                                           EXPECT_TRUE(view.update_upf_supply_state(id, {.is_off = true}));
                                       }
                               }},
                          Case{"a table's row", "modes.fast",
                               [](Powered &, WriteView &view)
                               { EXPECT_TRUE(view.update_upf_pst_state(view.root().get_upf_pst_state_by_name("modes.fast"), {.supply_states = std::vector<std::string>{"high", "off"}})); }},
                          Case{"a state's term", "SS_CORE.ON",
                               [](Powered &, WriteView &view)
                               {
                                   const auto terms = view.root().get_upf_power_state_terms(view.root().get_upf_power_state_by_name("SS_CORE.ON"));
                                   ASSERT_EQ(terms.size(), 1u);
                                   EXPECT_TRUE(view.update_upf_state_term(terms.front(), {.status = le::UpfSupplyStatus::OFF}));
                               }},
                          Case{"the mode's state", "PD_CORE.RUN", [](Powered &f, WriteView &view) { EXPECT_TRUE(view.update_sta_mode(f.mode, {.power_state = "PD_CORE.SLEEP"})); }}})
    {
        SCOPED_TRACE(c.what);
        Powered f;
        f.state(c.state);
        const auto all = f.setups();
        ASSERT_TRUE(all.contains("u_core/r1/D"));
        {
            WriteView view = f.session.write("edit");
            c.edit(f, view);
        }
        EXPECT_FALSE(f.setups().contains("u_core/r1/D"));
        f.undo();
        EXPECT_EQ(f.setups(), all);
    }

    // The strategy's control signal: without one, nothing isolates.
    Powered f;
    f.state("PD_CORE.SLEEP");
    ASSERT_EQ(f.constant("u_aon/u_iso/ISO"), true);
    {
        WriteView view = f.session.write("control");
        const le::Root &root = view.root();
        const auto controls = root.get_upf_isolation_controls(root.get_upf_isolation_by_name("PD_CORE.iso"));
        ASSERT_EQ(controls.size(), 1u);
        ASSERT_TRUE(view.delete_upf_control_signal(controls.front()));
    }
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), std::nullopt);
    f.undo();
    EXPECT_EQ(f.constant("u_aon/u_iso/ISO"), true);

    // The netlist: a register behind the core, then behind a port.
    {
        WriteView view = f.session.write("add");
        f.add(view, "r_new", "DFF_X1", {{"D", "core_q"}, {"CK", "clk"}});
    }
    EXPECT_FALSE(f.setups().contains("r_new/D"));
    f.state("PD_CORE.RUN");
    EXPECT_TRUE(f.setups().contains("r_new/D"));
}

TEST(PowerState, IsTheSameInASavedDesign)
{
    Powered f;
    f.state("PD_CORE.SLEEP");
    f.corner_volts("VDD_AON", 0.88);
    // Without what is said of the libraries, which aren't saved.
    const std::string all = f.body(sta::report::voltages), before = all.substr(0, all.find("It can't be timed"));
    const std::filesystem::path path = std::filesystem::temp_directory_path() / std::format("sta_power_state_{}.led", ::getpid());
    ASSERT_TRUE(f.session.write().write_db(path.string()));
    le::Session reopened;
    {
        le::ext::WriteView view = reopened.write("reopen");
        const auto read = view.read_db(path.string());
        std::filesystem::remove(path);
        ASSERT_TRUE(read) << read.error();
        const std::vector<std::string> libs{(sta::test::liberty_data_dir / "sta_tt_0p9v_nldm.lib").string()};
        ASSERT_TRUE(le::liberty::load_libraries(view, le::liberty::build_files(libs), libs));
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_mv"), "mv"))));
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    const le::ext::ReadView view = reopened.read();
    const auto after = sta::report::voltages(*sta::engine(ctx), view, {}, sta::test::TextReports::date);
    ASSERT_TRUE(after) << after.error().text;
    EXPECT_NE(after->find(before), std::string::npos) << *after;
}
