// How strongly a cell holds its output against noise (STA-121, plan
// §5.10.2): from CCS noise currents, Liberty's steady-state resistances and
// transition tables, in that order.

#include "delaycalc/ceff.hpp"
#include "si/holding.hpp"
#include "si/saturating_driver.hpp"

#include "design_fixture.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <format>
#include <string>
#include <string_view>

namespace
{
    using namespace sta::si;
    using sta::delaycalc::Thresholds;
    using R = NoiseRegion;

    constexpr double ns = 1e-9, ff = 1e-15;
    constexpr double load = 20 * ff;

    void near_rel(double actual, double expected, double rel = 1e-9) { EXPECT_NEAR(actual, expected, std::abs(expected) * rel); }

    // An inverting stage's current (mA) by input (0, 0.9 V) and output
    // (-0.9, 0, 0.9, 1.8 V). Held high (input 0) it pulls 2/0.9 mA/V below
    // the supply and 4 mA/V above; held low 1 mA/V above ground and 2 mA/V below.
    constexpr std::string_view inverting = R"("3, 2, 0, -3.6", "1.8, 0, -0.9, -1")";
    // The same with the inputs exchanged.
    constexpr std::string_view buffering = R"("1.8, 0, -0.9, -1", "3, 2, 0, -3.6")";
    // Half the current: the weaker of two.
    constexpr std::string_view weak = R"("1.5, 1, 0, -1.8", "0.9, 0, -0.45, -0.5")";

    std::string stage(std::string_view group, bool inverts, std::string_view type, std::string_view current, bool needed = true)
    {
        return std::format("{} () {{ is_needed : {}; is_inverting : {}; stage_type : {}; dc_current (dc) {{ values ({}); }} }}\n", group, needed,
                           inverts, type, current);
    }

    constexpr std::string_view tables = R"(rise_transition (d2) { values ("0.1, 0.2", "0.3, 0.33"); }
        fall_transition (d2) { values ("0.1, 0.15", "0.3, 0.38"); })";

    // A cell whose output pin holds `pin` and its one timing group `timing`.
    std::string cell(std::string_view name, std::string_view pin, std::string_view timing, std::string_view more = {})
    {
        return std::format(R"(cell ({}) {{
    pin (A) {{ direction : input; capacitance : 0.002; }}
    pin (Z) {{ direction : output; function : "!A"; {}
      timing () {{ related_pin : "A"; timing_sense : negative_unate;
        cell_rise (d2) {{ values ("1, 2", "3, 4"); }}
        cell_fall (d2) {{ values ("1, 2", "3, 4"); }}
        {} }} {} }} }}
)",
                           name, pin, timing, more);
    }

    std::string library(std::string_view cells)
    {
        return std::format(R"(library (hold) {{
  time_unit : "1ns"; voltage_unit : "1V"; current_unit : "1mA"; pulling_resistance_unit : "1kohm";
  capacitive_load_unit (1, pf);
  nom_voltage : 0.9;
  slew_lower_threshold_pct_rise : 20; slew_lower_threshold_pct_fall : 20;
  slew_upper_threshold_pct_rise : 80; slew_upper_threshold_pct_fall : 80;
  lu_table_template (d2) {{ variable_1 : input_net_transition; variable_2 : total_output_net_capacitance;
    index_1 ("0.1, 0.2"); index_2 ("0.01, 0.02"); }}
  dc_current_template (dc) {{ variable_1 : input_voltage; variable_2 : output_voltage;
    index_1 ("0, 0.9"); index_2 ("-0.9, 0, 0.9, 1.8"); }}
  {}
}}
)",
                           cells);
    }

    struct Holding
    {
        sta::test::DesignFixture f;
        const le::liberty::CompiledLibrary *lib;

        explicit Holding(std::string_view cells) : f("chain", {}, {library(cells)}), lib(f.libraries->library("hold")) { EXPECT_TRUE(lib); }

        std::optional<HoldingResistance> of(std::string_view name, NoiseRegion region, double farads = load) const
        {
            const le::liberty::CompiledCell *c = lib->cell(name);
            EXPECT_TRUE(c) << name;
            return c ? holding_resistance(*lib, *c, c->pin("Z"), region, Thresholds::of(lib), farads) : std::nullopt;
        }
        void expect(std::string_view name, HoldingSource source, double below_high, double above_low, double above_high, double below_low) const
        {
            SCOPED_TRACE(name);
            const double ohms[] = {below_high, above_low, above_high, below_low};
            for (R region : {R::below_high, R::above_low, R::above_high, R::below_low})
            {
                SCOPED_TRACE(static_cast<int>(region));
                const auto r = of(name, region);
                ASSERT_TRUE(r);
                EXPECT_EQ(holding_source_name(r->source), holding_source_name(source));
                near_rel(r->ohms, ohms[static_cast<int>(region)]);
            }
        }
    };
}

// The slope of a stage's current at each rail, on the side the noise is.
TEST(HoldingResistance, FromNoiseCurrents)
{
    const std::string steady = "steady_state_resistance_high : 9; steady_state_resistance_low : 9;";
    const Holding h(cell("PIN", stage("ccsn_last_stage", true, "both", inverting), steady) +
                    cell("BUFFERS", stage("ccsn_last_stage", false, "both", buffering), "") +
                    // One stage from input to output is an arc's first and only one.
                    cell("ONE_STAGE", "", stage("ccsn_first_stage", true, "both", inverting)) +
                    // With a last stage, the first one drives something else.
                    cell("TWO_STAGES", "", stage("ccsn_first_stage", true, "both", weak) + stage("ccsn_last_stage", true, "both", inverting)) +
                    cell("HALVES", "",
                         stage("ccsn_last_stage", true, "pull_up", inverting) + stage("ccsn_last_stage", true, "pull_down", weak)) +
                    // Which arc holds it isn't known: the weaker.
                    cell("TWO_ARCS", "", stage("ccsn_first_stage", true, "both", inverting),
                         "timing () { related_pin : \"A\"; timing_sense : negative_unate; when : \"A\"; " +
                             stage("ccsn_first_stage", true, "both", weak) + "}"));
    using enum HoldingSource;
    h.expect("PIN", noise_current, 450, 1000, 250, 500);
    h.expect("BUFFERS", noise_current, 450, 1000, 250, 500);
    h.expect("ONE_STAGE", noise_current, 450, 1000, 250, 500);
    h.expect("TWO_STAGES", noise_current, 450, 1000, 250, 500);
    h.expect("HALVES", noise_current, 450, 2000, 250, 1000);
    h.expect("TWO_ARCS", noise_current, 900, 2000, 500, 1000);
}

// Without a usable stage: the library's own resistances, then its
// transition tables, which are the switching driver's, at the sharpest input.
TEST(HoldingResistance, FallsBack)
{
    const std::string steady = std::string("steady_state_resistance_high : 1.2; steady_state_resistance_low : 1.1;") +
                               "steady_state_resistance_above_high : 0.6; steady_state_resistance_below_low : 0.5;";
    const Holding h(cell("STEADY", "", steady + std::string(tables)) +
                    cell("UNNEEDED", stage("ccsn_last_stage", true, "both", inverting, false), steady) +
                    // A current that doesn't depend on the output holds nothing.
                    cell("FLAT", stage("ccsn_last_stage", true, "both", R"("1, 1, 1, 1", "1, 1, 1, 1")"), steady) +
                    cell("TABLES", "", tables) + cell("NOTHING", "", ""));
    using enum HoldingSource;
    for (const char *name : {"STEADY", "UNNEEDED", "FLAT"})
        h.expect(name, steady_state, 1200, 1100, 600, 500);
    // 0.1 ns more for 10 fF more between 20 and 80 %: 0.3 of the swing at the full current, V / 4R, and from
    // half on less and less, which takes ln 4 / 4 instead of 0.3.
    const double near_rail = 1 / (4 * (0.3 + std::log(4.0) / 4));
    const double up = 1e4 * near_rail, down = 5e3 * near_rail;
    h.expect("TABLES", transition, up, down, up, down);
    const le::liberty::CompiledCell *c = h.lib->cell("TABLES");
    near_rel(h.of("TABLES", R::below_high)->ohms,
             sta::delaycalc::driver_resistance(c->arcs.front(), Thresholds::of(h.lib), 1, 0, 0.1 * ns / 0.6, load) * SaturatingDriver::held(0.2, 0.8));
    EXPECT_FALSE(h.of("NOTHING", R::below_high));
    EXPECT_FALSE(h.of("TABLES", R::below_high, 0)); // no load: no slope
    EXPECT_FALSE(holding_resistance(*h.lib, *c, c->pin("A"), R::below_high, Thresholds::of(h.lib), load));
    EXPECT_FALSE(holding_resistance(*h.lib, *c, -1, R::below_high, Thresholds::of(h.lib), load));
}

// A transistor gives as much through the resistance for some noise as the square law has it, and
// what the library says of noise stays.
TEST(HoldingResistance, WeakensWithTheNoise)
{
    const HoldingResistance r{.ohms = 1000, .source = HoldingSource::transition};
    const SaturatingDriver driver = SaturatingDriver::of(10e-12, 0.2, 0.8);
    const double near_rail = driver.speed(1e-12) / 1e-12;
    for (const double height : {0.0, 0.01, 0.1, 0.3, 0.5, 0.7, 1.0, 1.4})
    {
        SCOPED_TRACE(height);
        const HoldingResistance at = r.at(height);
        EXPECT_EQ(at.height, height);
        near_rel(at.ohms, height > 0 ? 1000 * near_rail * height / driver.speed(height) : 1000);
        near_rel(at.at(0.2).ohms, r.at(0.2).ohms);
        for (const HoldingSource given : {HoldingSource::noise_current, HoldingSource::steady_state})
            EXPECT_EQ((HoldingResistance{1000, given}.at(height).ohms), 1000);
    }
}
