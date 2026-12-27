// Cells timed with the library of their supplies' voltages (plan §5.11.4).

#include "report/audit.hpp"
#include "report_fixture.hpp"
#include "sta/timing.hpp"
#include "upf_lines.hpp"
#include "voltage_library.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace
{
    using sta::netlist::Index;

    using sta::test::library_at;

    // mv, whose core is at another voltage than the rest; its libraries are slower the lower
    // their voltage. Without voltages, all is timed at 0.9 V.
    struct Volts : sta::test::TextReports
    {
        Volts() : TextReports("mv", {}, {library_at("v72", 0.72, 2), library_at("v80", 0.8, 1.5)})
        {
            sdc({"create_clock -name CLK -period 10 [get_ports clk]", "set_input_delay 0 -clock CLK [get_ports d]", "set_output_delay 0 -clock CLK [get_ports out]"});
            sta::test::upf_lines(*this, sta::test::mv_intent);
        }
        void corner_volts(const std::string &supply, double volts)
        {
            le::ext::WriteView view = session.write("corner");
            const le::Root &root = view.root();
            const le::StaCornerId corner = root.get_sta_scenario(scenario)->corner;
            for (const auto id : root.get_sta_corner_supply_voltages(corner))
                if (root.get_sta_supply_voltage(id)->name == supply)
                {
                    ASSERT_TRUE(view.update_sta_supply_voltage(id, {.voltage = volts}));
                    return;
                }
            ASSERT_TRUE(view.create_sta_supply_voltage({.corner = corner, .name = supply, .voltage = volts}));
        }
        // A buffer and a register in the top design, after its register.
        void add_path()
        {
            le::ext::WriteView view = session.write("add");
            ASSERT_TRUE(view.create_net({.schematic = schematic, .name = "n_new"}));
            add(view, "b_new", "BUF_X1", {{"A", "out"}, {"Z", "n_new"}});
            add(view, "r_new", "DFF_X1", {{"D", "n_new"}, {"CK", "clk"}});
        }
        // The library that times a cell, or the error's id.
        std::string of(const std::string &cell, bool late = true, le::StaScenarioId in = {})
        {
            const le::ext::ReadView view = session.read();
            const auto binding = engine->scenario_binding(view, view.root().get_sta_scenario(in) ? in : scenario, late);
            if (!binding)
                return binding.error().id;
            const Index i = (*engine->netlist(view))->find_instance(cell);
            return (*binding)->libraries[i] ? (*binding)->libraries[i]->name() : "none";
        }
        std::map<std::string, double> all_slacks()
        {
            std::map<std::string, double> out;
            const le::ext::ReadView view = session.read();
            const auto made = engine->slacks(view, scenario);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            if (!made)
                return out;
            const auto &graph = (*made)->arrivals().graph();
            for (const auto &e : (*made)->endpoints())
                out[graph.netlist().pin_name(graph.vertices()[e.endpoint].pin) + (e.mm ? " setup" : " hold")] = e.slack;
            return out;
        }
        // The slacks, which an engine that starts from nothing has to give too.
        std::map<std::string, double> checked()
        {
            const auto followed = all_slacks();
            const auto own = std::exchange(engine, std::make_shared<sta::Engine>(ctx.other("liberty").value()));
            EXPECT_EQ(all_slacks(), followed);
            engine = own;
            return followed;
        }
    };
}

TEST(VoltageBinding, EachCellFromTheLibraryOfItsVoltage)
{
    Volts f;
    EXPECT_EQ(f.of("u_core/b1"), "sta_tt_0p9v");
    const auto plain = f.checked();
    f.corner_volts("VDD_AON", 0.9);
    f.corner_volts("VDD_CORE", 0.72); // the core's supply is switched from it
    EXPECT_EQ(f.of("u_core/b1"), "v72");
    EXPECT_EQ(f.of("u_core/r1"), "v72");
    EXPECT_EQ(f.of("r_out"), "sta_tt_0p9v");
    EXPECT_EQ(f.of("u_aon/u_iso"), "sta_tt_0p9v");
    const auto low = f.checked();
    EXPECT_LT(low.at("r_out/D setup"), plain.at("r_out/D setup"));
    EXPECT_GT(low.at("r_out/D hold"), plain.at("r_out/D hold"));
    EXPECT_EQ(low.at("out setup"), plain.at("out setup")) << "all at 0.9 V";
    f.undo(2);
    EXPECT_EQ(f.checked(), plain);
}

TEST(VoltageBinding, NoLibraryForAVoltage)
{
    Volts f;
    f.corner_volts("VDD_CORE", 0.65);
    EXPECT_EQ(f.of("u_core/b1"), "STA-UPF-021");
    {
        const le::ext::ReadView view = f.session.read();
        const auto made = f.engine->slacks(view, f.scenario);
        ASSERT_FALSE(made);
        EXPECT_EQ(made.error().id, "STA-UPF-021");
        EXPECT_NE(made.error().text.find("VDD at 0.65 V"), std::string::npos) << made.error().text;
        EXPECT_NE(made.error().text.find("u_core/"), std::string::npos) << made.error().text;
    }
    // The audit goes on, and says it.
    EXPECT_NE(f.text(sta::report::audit).find("STA-UPF-021"), std::string::npos);
    f.corner_volts("VDD_CORE", 0.8);
    EXPECT_EQ(f.of("u_core/b1"), "v80");
    f.checked();
}

TEST(VoltageBinding, FollowsEachThingItDependsOn)
{
    Volts f;
    // The corner's voltages, made and changed.
    f.corner_volts("VDD_CORE", 0.72);
    ASSERT_EQ(f.of("u_core/b1"), "v72");
    const auto at72 = f.checked();
    f.corner_volts("VDD_CORE", 0.8);
    EXPECT_EQ(f.of("u_core/b1"), "v80");
    const auto at80 = f.checked();
    EXPECT_NE(at80, at72);

    // Which supply a cell has.
    sta::test::upf_lines(f, {"connect_supply_net VDD_AON -pins {u_core/b1/VDD}"});
    f.corner_volts("VDD_AON", 0.9);
    EXPECT_EQ(f.of("u_core/b1"), "sta_tt_0p9v");
    EXPECT_EQ(f.of("u_core/r1"), "v80");
    EXPECT_NE(f.checked(), at80);
    f.undo(2);
    EXPECT_EQ(f.checked(), at80);

    // A cell resized, and one added.
    f.add_path();
    EXPECT_EQ(f.of("b_new"), "sta_tt_0p9v") << "its supply has no voltage";
    f.corner_volts("VDD_AON", 0.72);
    EXPECT_EQ(f.of("b_new"), "v72");
    f.checked();
    f.swap("b_new", "BUF_X2");
    EXPECT_EQ(f.of("b_new"), "v72");
    f.checked();

    // The corner's libraries.
    {
        le::ext::WriteView view = f.session.write("libraries");
        ASSERT_TRUE(view.update_sta_corner(view.root().get_sta_scenario(f.scenario)->corner, {.library_names = std::vector<std::string>{"sta_tt_0p9v", "v80"}}));
    }
    EXPECT_EQ(f.of("b_new"), "STA-UPF-021");
    f.undo();
    EXPECT_EQ(f.of("b_new"), "v72");
    f.checked();
}

TEST(VoltageBinding, FollowsTheMode)
{
    Volts f;
    const auto plain = f.checked();
    // SDC's voltages, with another for early analysis.
    f.sdc({"set_voltage 0.72 -min 0.8 -object_list VDD_CORE"});
    EXPECT_EQ(f.of("u_core/b1"), "v72");
    EXPECT_EQ(f.of("u_core/b1", false), "v80");
    const auto given = f.checked();
    EXPECT_NE(given, plain);
    f.undo();
    EXPECT_EQ(f.checked(), plain);

    // The power state's: 0.72 V for the core, 0.9 V for the rest.
    {
        le::ext::WriteView view = f.session.write("state");
        ASSERT_TRUE(view.update_sta_mode(f.mode, {.power_state = "PD_CORE.RUN"}));
    }
    EXPECT_EQ(f.of("u_core/b1"), "v72");
    EXPECT_EQ(f.of("u_core/b1", false), "v72");
    f.checked();
    sta::test::upf_lines(f, {"add_power_state -supply SS_CORE -update -state {LOW -supply_expr {power == {FULL_ON 0.8}}}",
                             "add_power_state -domain PD_CORE -update -state {SLOW -logic_expr {SS_CORE == LOW && SS_AON == ON}}"});
    {
        le::ext::WriteView view = f.session.write("state");
        ASSERT_TRUE(view.update_sta_mode(f.mode, {.power_state = "PD_CORE.SLOW"}));
    }
    EXPECT_EQ(f.of("u_core/b1"), "v80");
    f.checked();
    // Off, it needs no library.
    {
        le::ext::WriteView view = f.session.write("state");
        ASSERT_TRUE(view.update_sta_mode(f.mode, {.power_state = "PD_CORE.SLEEP"}));
    }
    EXPECT_EQ(f.of("u_core/b1"), "sta_tt_0p9v");
    f.checked();
}

TEST(VoltageBinding, OneModeOfACornerHasVoltages)
{
    Volts f;
    const le::StaModeId first = f.mode;
    const auto plain = f.checked();
    const le::StaScenarioId low = f.second("low");
    f.sdc({"create_clock -name CLK -period 10 [get_ports clk]", "set_input_delay 0 -clock CLK [get_ports d]", "set_output_delay 0 -clock CLK [get_ports out]",
           "set_voltage 0.72 -object_list VDD_CORE"});
    EXPECT_EQ(f.of("u_core/b1", true, low), "v72");
    EXPECT_EQ(f.of("u_core/b1"), "sta_tt_0p9v");
    EXPECT_EQ(f.checked(), plain);
    const le::StaScenarioId was = std::exchange(f.scenario, low);
    const auto slow = f.checked();
    EXPECT_LT(slow.at("r_out/D setup"), plain.at("r_out/D setup"));
    f.scenario = was;
    f.mode = first;
    EXPECT_EQ(f.checked(), plain);
    // The binding stays the same object where nothing changed, which the derates compare.
    const le::ext::ReadView view = f.session.read();
    const auto once = f.engine->scenario_binding(view, low, true);
    EXPECT_EQ(once->get(), f.engine->scenario_binding(view, low, true)->get());
    EXPECT_EQ(f.engine->scenario_binding(view, was, true)->get(), f.engine->corner_binding(view, view.root().get_sta_scenario(was)->corner, true)->get());
}

TEST(VoltageBinding, UnrelatedEditsKeepIt)
{
    Volts f;
    f.corner_volts("VDD_CORE", 0.72);
    const auto binding = [&]
    {
        const le::ext::ReadView view = f.session.read();
        return *f.engine->scenario_binding(view, f.scenario, true);
    };
    const auto before = binding();
    f.sdc({"set_load 0.01 [get_ports out]"});
    EXPECT_EQ(binding(), before);
    f.corner_volts("VDD_CORE", 0.7203); // the same library's
    EXPECT_EQ(binding(), before);
}

TEST(VoltageBinding, ResizesStayAtTheVoltage)
{
    Volts f;
    f.add_path();
    f.corner_volts("VDD_AON", 0.72);
    ASSERT_EQ(f.of("b_new"), "v72");
    sta::Timing timing = sta::Timing::of(f.session.handle());
    const auto results = timing.update();
    ASSERT_TRUE(results) << results.error().text;
    std::optional<double> now, then;
    {
        const le::ext::ReadView view = f.session.read();
        const auto estimate = timing.estimate_resize(*results, view, *results->pin("b_new/A"), "BUF_X2", f.scenario);
        ASSERT_TRUE(estimate) << estimate.error().text;
        now = estimate->setup.now;
        then = estimate->setup.resized;
    }
    ASSERT_TRUE(now && then);
    // The paths near it end at the register and at the port.
    const auto worst = [&]
    {
        const auto all = f.all_slacks();
        return std::min(all.at("r_new/D setup"), all.at("out setup"));
    };
    EXPECT_NEAR(*now, worst(), 1e-15);
    f.swap("b_new", "BUF_X2");
    EXPECT_EQ(f.of("b_new"), "v72");
    EXPECT_NEAR(*then, worst(), 1e-15);
    EXPECT_NE(*now, *then);
}

TEST(VoltageBinding, WarnsOnceOfASupplyThatIsntThere)
{
    Volts f;
    const auto said = [&]
    {
        const auto count = f.engine->messages().count("STA-UPF-012");
        return count ? count->count : 0u;
    };
    f.corner_volts("VDD_CORE", 0.72);
    f.all_slacks();
    EXPECT_EQ(said(), 0u);
    f.corner_volts("VDD_X", 1);
    f.all_slacks();
    EXPECT_EQ(said(), 1u);
    f.sdc({"set_load 0.01 [get_ports out]"});
    f.all_slacks();
    EXPECT_EQ(said(), 1u);
}
