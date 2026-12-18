// Liberty noise data (STA-015, plan §5.1.6): CCS noise stages of pins and
// timing groups with their dc_current, output_voltage and propagated_noise
// tables, referenced CCS noise (input_ccb, output_ccb), and the legacy noise
// immunity, propagated noise, steady-state and hyperbolic noise data.

#include "engine/engine.hpp"
#include "liberty/builder.hpp"
#include "liberty/compiled.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace
{
    using sta::liberty::BuildOptions;
    using sta::liberty::BuildResult;
    using sta::liberty::CellBuild;
    using sta::liberty::CompiledCcsnStage;
    using sta::liberty::CompiledLibrary;
    using sta::liberty::CompiledTable;
    using sta::liberty::StageBuild;
    using sta::liberty::TableArgs;
    using K = le::StaTableKind;
    using SK = le::StaCcsnStageKind;

    const std::filesystem::path liberty_dir = std::filesystem::path(STA_TEST_DATA_DIR) / "liberty";
    const std::string noise_file = (liberty_dir / "sta_tt_0p9v_noise.lib").string();
    constexpr double ns = 1e-9, pf = 1e-12, ma = 1e-3, kohm = 1e3;
    constexpr double vdd = 0.9;

    // The generator's closed forms (tests/gen/gen_liberty.py).
    double dc_current(bool first, double vin, double vout)
    {
        return first ? 0.05 - 0.2 * vin - 0.4 * vout : 0.5 - 0.6 * vin - 1.0 * vout;
    }

    BuildResult build_noise(BuildOptions options = {})
    {
        auto result = sta::liberty::build_file(noise_file, options);
        EXPECT_TRUE(result);
        if (!result)
            return {};
        for (const sta::Error &error : result->errors)
            ADD_FAILURE() << error.id << " " << error.text;
        return std::move(*result);
    }

    const CellBuild &cell(const BuildResult &result, std::string_view name)
    {
        for (const CellBuild &c : result.libraries.at(0).cells)
            if (c.data.name == name)
                return c;
        throw std::runtime_error(std::string(name));
    }

    int pin(const CellBuild &c, std::string_view name)
    {
        for (std::size_t i = 0; i < c.pins.size(); ++i)
            if (c.pins[i].name == name)
                return static_cast<int>(i);
        return -1;
    }

    const le::StaLibTableData *find(const std::vector<le::StaLibTableData> &tables, K kind)
    {
        for (const le::StaLibTableData &t : tables)
            if (t.kind == kind)
                return &t;
        return nullptr;
    }

    std::string library(std::string_view body)
    {
        return std::format(R"x(library (t) {{
  time_unit : "1ns";
  voltage_unit : "1V";
  current_unit : "1mA";
  pulling_resistance_unit : "1kohm";
  capacitive_load_unit (1, pf);
  lu_table_template (d2) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    index_1 ("0.1, 0.2");
    index_2 ("0.01, 0.02");
  }}
  dc_current_template (dc) {{
    variable_1 : input_voltage;
    variable_2 : output_voltage;
    index_1 ("0, 1");
    index_2 ("0, 1");
  }}
  output_voltage_template (ov) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    variable_3 : time;
  }}
  propagated_noise_template (pn) {{
    variable_1 : input_noise_height;
    variable_2 : input_noise_width;
    variable_3 : total_output_net_capacitance;
    variable_4 : time;
  }}
  iv_lut_template (iv) {{
    variable_1 : iv_output_voltage;
    index_1 ("0, 1");
  }}
  noise_lut_template (ni) {{
    variable_1 : input_noise_width;
    variable_2 : total_output_net_capacitance;
    index_1 ("0.1, 1");
    index_2 ("0.01, 0.1");
  }}
  {}
}}
)x",
                           body);
    }

    // A cell INV whose pin A holds `a_extra`, pin Z `z_extra` and Z's timing
    // group `timing_extra`.
    std::string inv(std::string_view a_extra, std::string_view z_extra = "", std::string_view timing_extra = "")
    {
        return std::format(R"x(cell (INV) {{
    pin (A) {{ direction : input; capacitance : 0.002; {} }}
    pin (Z) {{
      direction : output;
      function : "!A";
      {}
      timing () {{
        related_pin : "A";
        cell_rise (d2) {{ values ("1, 2", "3, 4"); }}
        {}
      }}
    }}
  }})x",
                           a_extra, z_extra, timing_extra);
    }

    constexpr std::string_view dc_table = R"x(dc_current (dc) { values ("1, 2", "3, 4"); })x";
}

// Every input pin's first stage and every output pin's last stage, with their
// attributes, dc_current tables and output_voltage vectors.
TEST(LibertyNoise, PinStages)
{
    BuildResult result = build_noise();
    ASSERT_FALSE(result.libraries.empty());
    const CellBuild &inv = cell(result, "INV_X1");
    ASSERT_GE(inv.pin_stages.size(), 2u);
    const int a = pin(inv, "A"), z = pin(inv, "Z");
    ASSERT_EQ(inv.pin_stages[a].size(), 1u);
    ASSERT_EQ(inv.pin_stages[z].size(), 1u);
    const StageBuild &first = inv.pin_stages[a][0];
    EXPECT_EQ(first.data.kind, SK::FIRST_STAGE);
    EXPECT_TRUE(first.data.is_needed);
    EXPECT_TRUE(first.data.is_inverting);
    EXPECT_EQ(first.data.stage_type, le::StaCcsnStageType::BOTH);
    ASSERT_TRUE(first.data.miller_cap_rise && first.data.miller_cap_fall);
    EXPECT_NEAR(*first.data.miller_cap_rise, 0.1 * 0.002 * pf, 1e-24);
    EXPECT_NEAR(*first.data.miller_cap_fall, 0.12 * 0.002 * pf, 1e-24);
    const StageBuild &last = inv.pin_stages[z][0];
    EXPECT_EQ(last.data.kind, SK::LAST_STAGE);
    EXPECT_FALSE(last.data.is_inverting);
    EXPECT_FALSE(last.data.miller_cap_rise);

    // dc_current: 2-D, by input and output voltage, in amperes.
    const le::StaLibTableData *dc = find(first.tables, K::DC_CURRENT);
    ASSERT_TRUE(dc);
    EXPECT_EQ(dc->variable_1, le::StaTableVariable::INPUT_VOLTAGE);
    EXPECT_EQ(dc->variable_2, le::StaTableVariable::OUTPUT_VOLTAGE);
    ASSERT_EQ(dc->index_1.size(), 4u);
    ASSERT_EQ(dc->values.size(), 16u);
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j)
            EXPECT_NEAR(dc->values[i * 4 + j], dc_current(true, dc->index_1[i], dc->index_2[j]) * ma, 1e-15);
    const CompiledTable compiled_dc(*find(last.tables, K::DC_CURRENT));
    TableArgs args;
    args.input_voltage = 0.45;
    args.output_voltage = 0.15;
    EXPECT_NEAR(compiled_dc.lookup(args), dc_current(false, 0.45, 0.15) * ma, 1e-15);

    // output_voltage_rise/fall: a vector per (slew, load), in volts.
    for (K kind : {K::OUTPUT_VOLTAGE_RISE, K::OUTPUT_VOLTAGE_FALL})
    {
        const le::StaLibTableData *t = find(first.tables, kind);
        ASSERT_TRUE(t);
        EXPECT_TRUE(t->currents.empty());
        EXPECT_TRUE(t->reference_times.empty());
        const CompiledTable table(*t);
        ASSERT_TRUE(table.is_ccs());
        EXPECT_EQ(table.variable(0), le::StaTableVariable::INPUT_NET_TRANSITION);
        EXPECT_EQ(table.variable(2), le::StaTableVariable::TIME);
        ASSERT_EQ(table.axis(0).size(), 3u);
        ASSERT_EQ(table.axis(1).size(), 3u);
        for (std::size_t i = 0; i < 3; ++i)
            for (std::size_t j = 0; j < 3; ++j)
            {
                const auto v = table.vector(i, j);
                ASSERT_EQ(v.voltages.size(), 5u);
                EXPECT_TRUE(v.currents.empty());
                const double s = table.axis(0)[i] / ns, c = table.axis(1)[j] / pf;
                for (std::size_t k = 0; k < 5; ++k)
                {
                    const double f = k / 4.0;
                    EXPECT_NEAR(v.times[k], (0.5 * s + f * (s + 5 * c)) * ns, 1e-18);
                    EXPECT_NEAR(v.voltages[k], vdd * (kind == K::OUTPUT_VOLTAGE_RISE ? f : 1 - f), 1e-9);
                }
            }
    }
}

// propagated_noise_high/low: 4-D (height, width, load, time) vectors.
TEST(LibertyNoise, PropagatedNoiseVectors)
{
    BuildResult result = build_noise();
    ASSERT_FALSE(result.libraries.empty());
    const CellBuild &nand = cell(result, "NAND2_X1");
    const StageBuild &first = nand.pin_stages[pin(nand, "B")][0];
    for (K kind : {K::PROPAGATED_NOISE_HIGH, K::PROPAGATED_NOISE_LOW})
    {
        const le::StaLibTableData *t = find(first.tables, kind);
        ASSERT_TRUE(t);
        EXPECT_EQ(t->variable_1, le::StaTableVariable::INPUT_NOISE_HEIGHT);
        EXPECT_EQ(t->variable_2, le::StaTableVariable::INPUT_NOISE_WIDTH);
        EXPECT_EQ(t->variable_3, le::StaTableVariable::TOTAL_OUTPUT_NET_CAPACITANCE);
        EXPECT_EQ(t->vector_offsets.size(), 9u);
        const CompiledTable table(*t);
        for (std::size_t i = 0; i < 2; ++i)
            for (std::size_t j = 0; j < 2; ++j)
                for (std::size_t k = 0; k < 2; ++k)
                {
                    const double h = table.axis(0)[i], w = table.axis(1)[j] / ns, c = table.axis(2)[k] / pf;
                    const auto v = table.vector(i, j, k);
                    ASSERT_EQ(v.voltages.size(), 5u);
                    const double p = 0.5 * h - 5 * c;
                    const std::array<double, 5> times{0, 0.5, 1, 1.5, 2}, shape{0, 0.5, 1, 0.5, 0};
                    for (std::size_t n = 0; n < 5; ++n)
                    {
                        EXPECT_NEAR(v.times[n], w * times[n] * ns, 1e-18);
                        EXPECT_NEAR(v.voltages[n], kind == K::PROPAGATED_NOISE_HIGH ? vdd - p * shape[n] : p * shape[n], 1e-9);
                    }
                }
        EXPECT_TRUE(table.vector(2, 0, 0).empty());
        EXPECT_TRUE(table.vector(0, 0, 2).empty());
    }
}

// Timing-level stages, and referenced CCS noise.
TEST(LibertyNoise, ArcStagesAndCcbs)
{
    BuildResult result = build_noise();
    ASSERT_FALSE(result.libraries.empty());
    const CellBuild &xor2 = cell(result, "XOR2_X1");
    const int a = pin(xor2, "A");
    for (const auto &arc : xor2.arcs)
    {
        if (arc.from_pin != a)
        {
            EXPECT_TRUE(arc.stages.empty());
            continue;
        }
        ASSERT_EQ(arc.stages.size(), 2u);
        EXPECT_EQ(arc.stages[0].data.when, "B");
        EXPECT_TRUE(arc.stages[0].data.is_inverting);
        EXPECT_EQ(arc.stages[1].data.when, "!B");
        EXPECT_FALSE(arc.stages[1].data.is_inverting);
        EXPECT_TRUE(find(arc.stages[0].tables, K::DC_CURRENT));
    }

    const CellBuild &nand = cell(result, "NAND2_X1");
    const auto &a_stages = nand.pin_stages[pin(nand, "A")];
    ASSERT_EQ(a_stages.size(), 2u);
    EXPECT_EQ(a_stages[1].data.kind, SK::INPUT_CCB);
    EXPECT_EQ(a_stages[1].data.name, "NAND2_X1_A");
    EXPECT_EQ(a_stages[1].data.related_ccb_node, "n_a");
    EXPECT_EQ(nand.pin_stages[pin(nand, "Z")][1].data.kind, SK::OUTPUT_CCB);
    for (const auto &arc : nand.arcs)
    {
        const std::string from = nand.pins[arc.from_pin].name;
        EXPECT_EQ(arc.data.propagating_ccbs, (std::vector<std::string>{"NAND2_X1_" + from, "NAND2_X1_Z"}));
        EXPECT_EQ(arc.data.active_input_ccbs, from == "B" ? std::vector<std::string>{"NAND2_X1_A"} : std::vector<std::string>{});
    }
}

// Noise immunity, propagated noise (legacy), steady-state current and
// resistance, tied_off and hyperbolic noise.
TEST(LibertyNoise, LegacyData)
{
    BuildResult result = build_noise();
    ASSERT_FALSE(result.libraries.empty());
    const CellBuild &inv = cell(result, "INV_X1");
    const auto &arc = inv.arcs.at(0);
    const le::StaLibTableData *immunity = find(arc.tables, K::NOISE_IMMUNITY_HIGH);
    ASSERT_TRUE(immunity);
    EXPECT_EQ(immunity->variable_1, le::StaTableVariable::INPUT_NOISE_WIDTH);
    TableArgs args;
    args.input_noise_width = 0.3 * ns;
    args.output_load = 0.02 * pf;
    EXPECT_NEAR(CompiledTable(*immunity).lookup(args), 0.5 - 0.1 * 0.3 + 1.0 * 0.02, 1e-9);
    EXPECT_NEAR(CompiledTable(*find(arc.tables, K::NOISE_IMMUNITY_BELOW_LOW)).lookup(args), 0.28 - 0.05 * 0.3 + 0.5 * 0.02, 1e-9);

    const le::StaLibTableData *height = find(arc.tables, K::PROPAGATED_NOISE_HEIGHT_HIGH);
    ASSERT_TRUE(height);
    EXPECT_EQ(height->variable_2, le::StaTableVariable::INPUT_NOISE_HEIGHT);
    args.input_noise_height = 0.3;
    args.output_load = 0.05 * pf;
    EXPECT_NEAR(CompiledTable(*height).lookup(args), 0.1 * 0.3 + 0.5 * 0.3 - 1.0 * 0.05, 1e-9);
    // A width table's values are times.
    EXPECT_NEAR(CompiledTable(*find(arc.tables, K::PROPAGATED_NOISE_WIDTH_LOW)).lookup(args),
                (0.01 + 1.1 * 0.3 + 0.05 * 0.3 + 0.5 * 0.05) * ns, 1e-18);

    const le::StaLibTableData *iv_high = find(arc.tables, K::STEADY_STATE_CURRENT_HIGH);
    ASSERT_TRUE(iv_high);
    EXPECT_EQ(iv_high->variable_1, le::StaTableVariable::IV_OUTPUT_VOLTAGE);
    TableArgs iv;
    iv.output_voltage = 0.6;
    EXPECT_NEAR(CompiledTable(*iv_high).lookup(iv), -2.0 * (0.6 - vdd) * ma, 1e-15);
    EXPECT_NEAR(CompiledTable(*find(arc.tables, K::STEADY_STATE_CURRENT_LOW)).lookup(iv), 2.0 * 0.6 * ma, 1e-15);
    ASSERT_TRUE(arc.data.steady_state_resistance_high && arc.data.steady_state_resistance_below_low);
    EXPECT_NEAR(*arc.data.steady_state_resistance_high, 1.2 * kohm, 1e-9);
    EXPECT_NEAR(*arc.data.steady_state_resistance_below_low, 0.5 * kohm, 1e-9);
    EXPECT_FALSE(arc.data.tied_off);

    // A three-state enable arc has the tristate I-V curve only.
    const CellBuild &tbuf = cell(result, "TBUF_X1");
    for (const auto &a : tbuf.arcs)
        EXPECT_EQ(find(a.tables, K::STEADY_STATE_CURRENT_TRISTATE) != nullptr,
                  a.data.timing_type == le::StaTimingType::THREE_STATE_ENABLE);

    // Tie cells: a tied_off timing group with no related pin.
    const CellBuild &tiehi = cell(result, "TIEHI_X1");
    ASSERT_EQ(tiehi.arcs.size(), 1u);
    EXPECT_TRUE(tiehi.arcs[0].data.tied_off);
    EXPECT_EQ(tiehi.arcs[0].from_pin, -1);
    EXPECT_TRUE(find(tiehi.arcs[0].tables, K::STEADY_STATE_CURRENT_HIGH));
    EXPECT_FALSE(find(tiehi.arcs[0].tables, K::STEADY_STATE_CURRENT_LOW));

    // Hyperbolic noise: height (V), area (V*s) and width (s).
    const auto &a_pin = inv.pins[pin(inv, "A")];
    ASSERT_EQ(a_pin.hyperbolic_noise_high.size(), 3u);
    EXPECT_NEAR(a_pin.hyperbolic_noise_high[0], 0.3, 1e-12);
    EXPECT_NEAR(a_pin.hyperbolic_noise_high[1], 0.09 * ns, 1e-21);
    EXPECT_NEAR(a_pin.hyperbolic_noise_high[2], 0.02 * ns, 1e-21);
    EXPECT_TRUE(a_pin.hyperbolic_noise_above_high.empty());
    EXPECT_EQ(cell(result, "INV_X2").pins[0].hyperbolic_noise_below_low.size(), 3u);
}

// skip_noise leaves every kind of noise data out.
TEST(LibertyNoise, SkipNoise)
{
    BuildResult result = build_noise(BuildOptions{.skip_noise = true});
    ASSERT_FALSE(result.libraries.empty());
    const auto &lib = result.libraries[0];
    EXPECT_EQ(lib.data.skipped, std::vector<std::string>{"noise"});
    for (const CellBuild &c : lib.cells)
    {
        for (const auto &stages : c.pin_stages)
            EXPECT_TRUE(stages.empty()) << c.data.name;
        for (const auto &p : c.pins)
            EXPECT_TRUE(p.hyperbolic_noise_high.empty() && p.hyperbolic_noise_below_low.empty()) << c.data.name;
        for (const auto &arc : c.arcs)
        {
            EXPECT_TRUE(arc.stages.empty()) << c.data.name;
            EXPECT_FALSE(arc.data.steady_state_resistance_high) << c.data.name;
            EXPECT_TRUE(arc.data.propagating_ccbs.empty()) << c.data.name;
            for (const auto &t : arc.tables)
                EXPECT_LT(t.kind, K::DC_CURRENT) << c.data.name;
        }
    }
    // The timing data is unchanged.
    BuildResult full = build_noise();
    ASSERT_FALSE(full.libraries.empty());
    EXPECT_EQ(cell(result, "INV_X1").arcs.at(0).tables.size() + 10, cell(full, "INV_X1").arcs.at(0).tables.size());
}

// Created in a session, compiled, and deleted with the library.
TEST(LibertyNoise, CreatedAndCompiled)
{
    le::ext::register_all();
    le::Session session;
    le::ext::ExtensionContext ctx(session.handle(), "sta");
    auto engine = sta::engine(ctx);
    BuildResult result = build_noise();
    ASSERT_FALSE(result.libraries.empty());
    std::size_t expected_stages = 0;
    for (const CellBuild &c : result.libraries[0].cells)
    {
        for (const auto &stages : c.pin_stages)
            expected_stages += stages.size();
        for (const auto &arc : c.arcs)
            expected_stages += arc.stages.size();
    }
    le::StaLibraryId id;
    {
        le::ext::WriteView view = session.write("read");
        auto created = sta::liberty::create_library(view, std::move(result.libraries[0]));
        ASSERT_TRUE(created) << created.error().text;
        id = *created;
    }
    {
        le::ext::ReadView view = session.read();
        const le::Root &root = view.root();
        EXPECT_EQ(root.get_sta_lib_ccsn_stage_ids().size(), expected_stages);
        for (le::StaLibCcsnStageId s : root.get_sta_lib_ccsn_stage_ids())
        {
            const le::StaLibCcsnStageData *stage = root.get_sta_lib_ccsn_stage(s);
            EXPECT_NE(stage->pin.valid(), stage->arc.valid());
            EXPECT_FALSE(root.get_sta_lib_ccsn_stage_tables(s).empty());
            for (le::StaLibTableId t : root.get_sta_lib_ccsn_stage_tables(s))
                EXPECT_EQ(root.get_sta_lib_table(t)->ccsn_stage, s);
        }

        auto libraries = engine->libraries(root);
        const CompiledLibrary *lib = libraries->library("sta_tt_0p9v_noise");
        ASSERT_TRUE(lib);
        const auto *nand = lib->cell("NAND2_X1");
        ASSERT_TRUE(nand);
        const auto &a = nand->pins[nand->pin("A")];
        ASSERT_EQ(a.ccsn_stages.size(), 2u);
        EXPECT_EQ(a.ccsn_stages[0].kind, SK::FIRST_STAGE);
        const CompiledCcsnStage *ccb = a.ccb("NAND2_X1_A");
        ASSERT_TRUE(ccb);
        EXPECT_EQ(ccb->kind, SK::INPUT_CCB);
        EXPECT_FALSE(a.ccb("NAND2_X1_Z"));
        EXPECT_TRUE(nand->pins[nand->pin("Z")].ccb("NAND2_X1_Z"));
        const CompiledTable *pn = a.ccsn_stages[0].table(K::PROPAGATED_NOISE_LOW);
        ASSERT_TRUE(pn);
        EXPECT_EQ(pn->vector(1, 1, 1).voltages.size(), 5u);

        const auto *inv = lib->cell("INV_X1");
        const auto &arc = inv->arcs.at(0);
        ASSERT_TRUE(arc.steady_state_resistance[0] && arc.steady_state_resistance[3]);
        EXPECT_NEAR(*arc.steady_state_resistance[0], 1.2 * kohm, 1e-9);
        EXPECT_TRUE(arc.table(K::NOISE_IMMUNITY_LOW));
        const auto &hyper = inv->pins[inv->pin("A")].hyperbolic_noise;
        ASSERT_TRUE(hyper[0] && hyper[1]);
        EXPECT_FALSE(hyper[2]);
        EXPECT_NEAR(hyper[1]->height, 0.28, 1e-12);
        EXPECT_EQ(nand->arcs.at(0).propagating_ccbs.size(), 2u);
        EXPECT_TRUE(lib->cell("TIELO_X1")->arcs.at(0).tied_off);
        const auto *xor2 = lib->cell("XOR2_X1");
        std::size_t arc_stages = 0;
        for (const auto &x : xor2->arcs)
            arc_stages += x.ccsn_stages.size();
        EXPECT_EQ(arc_stages, 2u);
    }
    {
        le::ext::WriteView view = session.write("delete");
        ASSERT_TRUE(view.delete_sta_library(id));
    }
    le::ext::ReadView view = session.read();
    EXPECT_TRUE(view.root().get_sta_lib_ccsn_stage_ids().empty());
    EXPECT_TRUE(view.root().get_sta_lib_table_ids().empty());
}

// A polynomial steady-state current is reported unsupported, not an error.
TEST(LibertyNoise, PolynomialUnsupported)
{
    BuildResult result = sta::liberty::build_text(
        library(inv("", "", R"x(steady_state_current_low (iv) { orders ("1"); coefs ("1, 2"); })x")), "t.lib");
    EXPECT_TRUE(result.ok()) << result.errors[0].text;
    ASSERT_FALSE(result.libraries.empty());
    EXPECT_FALSE(find(result.libraries[0].cells.at(0).arcs.at(0).tables, K::STEADY_STATE_CURRENT_LOW));
}

TEST(LibertyNoise, Errors)
{
    struct Case
    {
        std::string body;
        std::string id;
        std::string text;
    };
    const std::string stage = std::format("ccsn_first_stage () {{ is_inverting : true; {} }}", dc_table);
    const std::vector<Case> cases{
        {inv(std::format("ccsn_first_stage () {{ {} }}", dc_table)), "STA-LIB-012", "ccsn_first_stage needs is_inverting"},
        {inv(std::format("ccsn_first_stage () {{ is_inverting : true; stage_type : sideways; {} }}", dc_table)), "STA-LIB-012",
         "stage_type 'sideways'"},
        {inv("", stage), "STA-LIB-012", "ccsn_first_stage can't be on OUTPUT pin Z"},
        {inv(std::format("ccsn_last_stage () {{ is_inverting : true; {} }}", dc_table)), "STA-LIB-012",
         "ccsn_last_stage can't be on INPUT pin A"},
        {inv(std::format("input_ccb () {{ is_inverting : true; {} }}", dc_table)), "STA-LIB-012", "input_ccb needs a name"},
        {inv(std::format("ccsn_first_stage () {{ is_inverting : true; when : \"Q\"; {} }}", dc_table)), "STA-LIB-015", "Q"},
        {inv("", "", R"x(propagating_ccb ("NOPE");)x"), "STA-LIB-015", "propagating_ccb NOPE isn't an input_ccb or output_ccb of cell INV"},
        {inv("hyperbolic_noise_low () { height_coefficient : 0.1; width_coefficient : 0.1; }"), "STA-LIB-012",
         "hyperbolic_noise_low needs height_coefficient, area_coefficient and width_coefficient"},
        {inv(R"x(ccsn_first_stage () { is_inverting : true; output_voltage_rise () {
          vector (ov) { index_1 ("0.1"); index_2 ("0.01"); index_3 ("0.2, 0.1"); values ("0, 1"); } } })x"),
         "STA-LIB-008", "isn't strictly increasing"},
        {inv(R"x(ccsn_first_stage () { is_inverting : true; propagated_noise_low () {
          vector (pn) { index_1 ("0.1"); index_2 ("0.1"); index_3 ("0.01"); index_4 ("0, 1"); values ("0"); } } })x"),
         "STA-LIB-008", "vector has 1 values; its times need 2"},
        {inv("", "", R"x(noise_immunity_low (pn) { values ("1"); })x"), "STA-LIB-007", "has four variables"},
        {"cell (T) { pin (Z) { direction : output; function : \"0\"; "
         "timing () { tied_off : true; steady_state_current_high (iv) { values (\"1, 2\"); } } } }",
         "STA-LIB-012", "tied_off pin Z (function 0) can't have steady_state_current_high"},
        {"cell (T) { pin (Z) { direction : output; function : \"1\"; "
         "timing () { tied_off : true; noise_immunity_high (ni) { values (\"1, 2\", \"3, 4\"); } } } }",
         "STA-LIB-012", "tied_off pin Z can't have noise immunity or propagation"},
    };
    for (const Case &c : cases)
    {
        BuildResult result = sta::liberty::build_text(library(c.body), "t.lib");
        ASSERT_FALSE(result.ok()) << c.text;
        EXPECT_EQ(result.errors[0].id, c.id) << c.text << ": " << result.errors[0].text;
        EXPECT_NE(result.errors[0].text.find(c.text), std::string::npos) << result.errors[0].text;
    }
    // A stage that isn't needed doesn't need is_inverting, and a timing
    // stage's when may name another pin.
    BuildResult ok = sta::liberty::build_text(
        library(inv(std::format("ccsn_first_stage () {{ is_needed : false; {} }}", dc_table), "",
                    std::format("ccsn_last_stage () {{ is_inverting : false; when : \"A\"; {} }}", dc_table))),
        "t.lib");
    EXPECT_TRUE(ok.ok()) << ok.errors[0].text;
}
