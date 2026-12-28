// Cells timed with the library of their supplies' voltages (plan §5.11.4).

#include "current_library.hpp"
#include "delaycalc/interpolated_cell.hpp"
#include "model/voltage_model.hpp"
#include "report/audit.hpp"
#include "report/delay_calculation.hpp"
#include "report/limits.hpp"
#include "report/supplies.hpp"
#include "report_fixture.hpp"
#include "results/voltage_models.hpp"
#include "search/pulses.hpp"
#include "sta/timing.hpp"
#include "upf_lines.hpp"
#include "voltage_library.hpp"

#include <liberty/store.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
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
        Volts() : Volts(std::vector<std::string>{library_at("v72", 0.72, 2), library_at("v80", 0.8, 1.5)}) {}
        explicit Volts(const std::vector<std::string> &libraries) : TextReports("mv", {}, libraries)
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
        // The analysis of the libraries at 0.72, 0.8 and 0.9 V, but linear and with these margins.
        void model(double early = 0, double late = 0, const std::string &cells = "*")
        {
            const std::vector<std::string> args{"-libraries", "v72 v80 sta_tt_0p9v", "-cells", cells};
            const auto done = sta::results::analyze_voltage_scaling(ctx, *engine, args);
            ASSERT_TRUE(done) << done.error().text;
            le::ext::WriteView view = session.write("model");
            le::StaVoltageModelData data = *view.root().get_sta_voltage_model(sta::model::voltage_models(view.root()).front());
            data.method = le::StaVoltageMethod::LINEAR;
            // Margins have to go with the errors.
            data.delay_median = data.delay_p95 = data.delay_max = data.delay_too_high = 0;
            data.slew_median = data.slew_p95 = data.slew_max = data.slew_too_high = 0;
            data.early_margin = early;
            data.late_margin = late;
            const auto stored = sta::model::store_voltage_model(view, data);
            ASSERT_TRUE(stored) << stored.error().text;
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

// The level shifter has one supply, and is made for a lower swing at its input.
TEST(VoltageBinding, WhichNetsCross)
{
    Volts f;
    f.corner_volts("VDD_AON", 0.9);
    f.corner_volts("VDD_CORE", 0.72);
    const std::string report = f.text(sta::report::voltages);
    EXPECT_NE(report.find("2 connections from a driver to a load are between two voltages."), std::string::npos) << report;
    const le::ext::ReadView view = f.session.read();
    const auto delays = f.engine->delay_calc(view, f.scenario);
    ASSERT_TRUE(delays) << delays.error().text;
    const auto &graph = (*delays)->graph();
    std::vector<std::string> loads;
    for (std::uint32_t e = 0; e < graph.edges().size(); ++e)
        if ((*delays)->crossing(e, sta::delaycalc::late))
            loads.push_back(graph.netlist().pin_name(graph.vertices()[graph.edges()[e].to].pin));
    std::ranges::sort(loads);
    EXPECT_EQ(loads, (std::vector<std::string>{"u_core/r1/CK", "u_core/r1/D"}));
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

namespace
{
    // Every value of the libraries is in proportion to 2, 1.5 and 1: at 0.76 V to 1.75.
    void as_a_library_would(const std::function<std::string(const std::string &)> &as)
    {
        const std::vector<std::string> libraries{as(library_at("sta_tt_0p9v", 0.9, 1)), as(library_at("v72", 0.72, 2)), as(library_at("v80", 0.8, 1.5))};
        std::vector<std::string> with = libraries;
        with.push_back(as(library_at("v76", 0.76, 1.75)));
        Volts exact(with), f(libraries);
        for (Volts *one : {&exact, &f})
        {
            one->add_path();
            one->corner_volts("VDD_AON", 0.9);
            one->corner_volts("VDD_CORE", 0.76);
        }
        ASSERT_EQ(exact.of("u_core/b1"), "v76");
        EXPECT_EQ(f.of("u_core/b1"), "STA-UPF-021");
        f.option("voltage_scaling", "interpolate");
        EXPECT_EQ(f.of("u_core/b1"), "STA-UPF-021") << "no voltage model";
        f.model();
        EXPECT_EQ(f.of("u_core/b1"), "v72") << "the one below";
        const auto real = exact.checked(), made = f.checked();
        ASSERT_EQ(made.size(), real.size());
        for (const auto &[at, slack] : real)
            EXPECT_NEAR(made.at(at), slack, 2e-15) << at;
    }
}

TEST(VoltageBinding, InterpolatesAsALibraryWould) { as_a_library_would([](const std::string &text) { return text; }); }

TEST(VoltageBinding, InterpolatesOutputCurrents)
{
    as_a_library_would([](const std::string &text) { return sta::test::with_currents(text, {.curved = true, .receivers = true}); });
}

TEST(VoltageBinding, InterpolationFollowsEachThingItDependsOn)
{
    Volts f;
    f.model();
    f.corner_volts("VDD_CORE", 0.76);
    EXPECT_EQ(f.of("u_core/b1"), "STA-UPF-021") << "it isn't asked for";
    f.option("voltage_scaling", "interpolate");
    const auto plain = f.checked();
    const auto cell = [&]
    {
        const le::ext::ReadView view = f.session.read();
        return (*f.engine->scenario_binding(view, f.scenario, true))->cells[(*f.engine->netlist(view))->find_instance("u_core/b1")];
    };
    const auto *const before = cell();
    // The voltage.
    f.corner_volts("VDD_CORE", 0.77);
    const auto higher = f.checked();
    EXPECT_GT(higher.at("r_out/D setup"), plain.at("r_out/D setup"));
    f.undo();
    EXPECT_EQ(f.checked(), plain);
    // The model's margins, and whether there is one.
    {
        le::ext::WriteView view = f.session.write("margins");
        ASSERT_TRUE(view.update_sta_voltage_model(sta::model::voltage_models(view.root()).front(), {.early_margin = 0.1, .late_margin = 0.2}));
    }
    const auto safer = f.checked();
    EXPECT_LT(safer.at("r_out/D setup"), plain.at("r_out/D setup"));
    EXPECT_LT(safer.at("r_out/D hold"), plain.at("r_out/D hold"));
    f.undo();
    EXPECT_EQ(f.checked(), plain);
    {
        le::ext::WriteView view = f.session.write("none");
        ASSERT_TRUE(view.delete_sta_voltage_model(sta::model::voltage_models(view.root()).front()));
    }
    EXPECT_EQ(f.of("u_core/b1"), "STA-UPF-021");
    f.undo();
    EXPECT_EQ(f.checked(), plain);
    // Its method.
    {
        le::ext::WriteView view = f.session.write("method");
        le::StaVoltageModelData data = *view.root().get_sta_voltage_model(sta::model::voltage_models(view.root()).front());
        data.method = le::StaVoltageMethod::LOG;
        ASSERT_TRUE(sta::model::store_voltage_model(view, data));
    }
    EXPECT_GT(f.checked().at("r_out/D setup"), plain.at("r_out/D setup")) << "less than in proportion";
    f.undo();
    EXPECT_EQ(f.checked(), plain);
    // The option.
    f.option("voltage_scaling", "exact");
    EXPECT_EQ(f.of("u_core/b1"), "STA-UPF-021");
    f.undo();
    EXPECT_EQ(f.checked(), plain);
    // The same object for the same cell, which is how what is timed again is found.
    const auto *const now = cell();
    f.sdc({"set_load 0.01 [get_ports out]"});
    EXPECT_EQ(cell(), now);
    (void)before;
}

// The same name with other contents: nothing made of the old ones is used.
TEST(VoltageBinding, InterpolationFollowsTheLibrariesContents)
{
    Volts f;
    f.model();
    f.option("voltage_scaling", "interpolate");
    f.corner_volts("VDD_CORE", 0.76);
    const auto plain = f.checked();
    {
        le::ext::WriteView view = f.session.write("read again");
        for (const auto &library : f.engine->libraries(view.root())->libraries())
            if (library->name() == "v72")
                ASSERT_TRUE(view.delete_liberty_library(library->id()));
        std::vector<liberty::Result<liberty::BuildResult>> builds;
        builds.push_back(liberty::build_text(library_at("v72", 0.72, 4), "v72.lib"));
        ASSERT_TRUE(liberty::load_libraries(view, std::move(builds), {"v72.lib"}));
    }
    EXPECT_EQ(f.of("u_core/b1"), "STA-UPF-021") << "it was measured with the other";
    f.model();
    EXPECT_LT(f.checked().at("r_out/D setup"), plain.at("r_out/D setup"));
}

TEST(VoltageBinding, ResizesAreInterpolated)
{
    Volts f;
    f.model(0.02, 0.05);
    f.option("voltage_scaling", "interpolate");
    f.add_path();
    f.corner_volts("VDD_AON", 0.76);
    ASSERT_EQ(f.of("b_new"), "v72");
    sta::Timing timing = sta::Timing::of(f.session.handle());
    const auto results = timing.update();
    ASSERT_TRUE(results) << results.error().text;
    std::optional<double> then;
    {
        const le::ext::ReadView view = f.session.read();
        const auto estimate = timing.estimate_resize(*results, view, *results->pin("b_new/A"), "BUF_X2", f.scenario);
        ASSERT_TRUE(estimate) << estimate.error().text;
        then = estimate->setup.resized;
    }
    // Another margin puts the results out of date.
    {
        le::ext::WriteView view = f.session.write("margin");
        ASSERT_TRUE(view.update_sta_voltage_model(sta::model::voltage_models(view.root()).front(), {.late_margin = 0.06}));
    }
    EXPECT_FALSE(timing.up_to_date(*results, f.session.read()));
    f.undo();
    f.swap("b_new", "BUF_X2");
    const auto all = f.checked();
    EXPECT_NEAR(*then, std::min(all.at("r_new/D setup"), all.at("out setup")), 1e-15);
}

TEST(VoltageBinding, InterpolatedCellsVaryAsTheOneBelow)
{
    Volts f;
    f.model();
    f.option("voltage_scaling", "interpolate");
    f.corner_volts("VDD_CORE", 0.76);
    f.option("statistical_timing", "on");
    // Only what the cell itself brings.
    f.option("statistical_transitions", "false");
    {
        le::ext::WriteView view = f.session.write("vary");
        const le::StaCornerId corner = view.root().get_sta_scenario(f.scenario)->corner;
        ASSERT_TRUE(view.create_sta_cell_variation({.corner = corner, .ratio = 0.05}));
        ASSERT_TRUE(view.create_sta_cell_variation({.corner = corner, .cells = {"v72/*"}, .ratio = 0.1}));
    }
    f.checked();
    const le::ext::ReadView view = f.session.read();
    const auto delays = f.engine->delay_calc(view, f.scenario);
    ASSERT_TRUE(delays);
    const auto &graph = (*delays)->graph();
    const Index b1 = graph.netlist().find_instance("u_core/b1");
    std::size_t seen = 0;
    for (std::uint32_t e = 0; e < graph.edges().size(); ++e)
        if (graph.edges()[e].kind == sta::graph::EdgeKind::cell && graph.netlist().pins()[graph.vertices()[graph.edges()[e].from].pin].instance == b1)
            if (const auto t = (*delays)->edge(e); t.has(1, 0, 0))
            {
                EXPECT_NEAR((*delays)->sigma(e, 1, 0, 0), 0.1 * std::abs(t.delay[1][0][0]), 1e-18);
                ++seen;
            }
    EXPECT_GT(seen, 0u);
}

TEST(VoltageBinding, LimitsOfInterpolatedCellsAreTheStricter)
{
    // In femtofarads, at each voltage; b1 drives more than 0.01.
    const auto limited = [](const std::string &text, const char *limit)
    {
        std::string out = text;
        const std::string from = "max_capacitance : 0.1;";
        for (std::size_t at = 0; (at = out.find(from, at)) != std::string::npos; at += from.size())
            out.replace(at, from.size(), std::string("max_capacitance : ") + limit + ";");
        return out;
    };
    const auto least = [&](const char *low, const char *high)
    {
        Volts f({limited(library_at("v72", 0.72, 2), low), limited(library_at("v80", 0.8, 1.5), high)});
        f.model();
        f.option("voltage_scaling", "interpolate");
        f.corner_volts("VDD_CORE", 0.76);
        const le::ext::ReadView view = f.session.read();
        const auto slacks = f.engine->slacks(view, f.scenario);
        EXPECT_TRUE(slacks) << (slacks ? "" : slacks.error().text);
        const auto checks = sta::report::scenario_limits(*f.engine, view.root(), *view.root().get_sta_scenario(f.scenario), **slacks, 0xff, true);
        EXPECT_TRUE(checks);
        const Index out = (*f.engine->netlist(view))->find_pin("u_core/b1/Z");
        for (const auto &c : checks->checks)
            if (c.pin == out && c.kind == sta::search::LimitKind::max_capacitance)
                return c.limit * 1e15;
        return 0.0;
    };
    EXPECT_NEAR(least("0.05", "0.03"), 30, 1e-9);
    EXPECT_NEAR(least("0.02", "0.03"), 20, 1e-9);
}

TEST(VoltageBinding, PulsesOfInterpolatedCellsAreTheLonger)
{
    const auto with = [](const std::string &text, const char *width)
    {
        const std::size_t cell = text.find("  cell (DFF_X1) {"), pin = text.find("pin (CK) {", cell);
        EXPECT_NE(pin, std::string::npos);
        return text.substr(0, pin + 10) + "\n      min_pulse_width_high : " + width + ";" + text.substr(pin + 10);
    };
    const auto width = [&](const char *low, const char *high)
    {
        Volts f({with(library_at("v72", 0.72, 2), low), with(library_at("v80", 0.8, 1.5), high)});
        f.model();
        f.option("voltage_scaling", "interpolate");
        f.corner_volts("VDD_CORE", 0.76);
        const le::ext::ReadView view = f.session.read();
        const auto slacks = f.engine->slacks(view, f.scenario);
        EXPECT_TRUE(slacks) << (slacks ? "" : slacks.error().text);
        const auto checks = sta::search::check_pulses(view.root(), **slacks, 0xff, true, nullptr, nullptr);
        const Index ck = (*f.engine->netlist(view))->find_pin("u_core/r1/CK");
        for (const auto &c : checks.checks)
            if (c.pin == ck && c.kind == sta::search::PulseKind::high)
                return c.limit * 1e9;
        return 0.0;
    };
    EXPECT_NEAR(width("0.7", "0.6"), 0.7, 1e-9);
    EXPECT_NEAR(width("0.6", "0.7"), 0.7, 1e-9);
}

TEST(VoltageBinding, ReportCountsInterpolatedCells)
{
    Volts f;
    f.model(0.02, 0.05);
    f.corner_volts("VDD_CORE", 0.76);
    EXPECT_NE(f.text(sta::report::voltages).find("It can't be timed: [STA-UPF-021]"), std::string::npos);
    f.option("voltage_scaling", "interpolate");
    const std::string report = f.text(sta::report::voltages);
    EXPECT_NE(report.find("Cells interpolated between libraries"), std::string::npos) << report;
    EXPECT_NE(report.find("v72"), std::string::npos) << report;
    EXPECT_NE(report.find("2.0 %"), std::string::npos) << report;
    EXPECT_NE(report.find("5.0 %"), std::string::npos) << report;
    EXPECT_NE(report.find("without a margin"), std::string::npos) << report;
    {
        const le::ext::ReadView view = f.session.read();
        const auto delays = f.engine->delay_calc(view, f.scenario);
        const auto &n = (*delays)->graph().netlist();
        const auto calculation = sta::report::delay_calculation(**delays, n.find_pin("u_core/b1/A"), n.find_pin("u_core/b1/Z"), {});
        ASSERT_TRUE(calculation);
        EXPECT_NE(calculation->find("Interpolated between libraries v72 and v80 to 0.76 V, with +5.0 % on delays and transitions"), std::string::npos) << *calculation;
    }
    f.corner_volts("VDD_CORE", 0.8);
    EXPECT_EQ(f.text(sta::report::voltages).find("interpolated"), std::string::npos);
}
