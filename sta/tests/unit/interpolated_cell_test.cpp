// A cell between two libraries' voltages, by hand (plan §5.11.4).

#include "delaycalc/interpolated_cell.hpp"
#include "engine/engine.hpp"
#include <le/liberty.hpp>
#include "voltage_library.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <memory>
#include <string>

namespace
{
    using namespace sta;
    using namespace sta::delaycalc;
    using test::VoltageLibrary;
    using Kind = le::LibertyTableKind;
    using Method = le::StaVoltageMethod;

    std::string changed(std::string text, const std::string &from, const std::string &to)
    {
        const std::size_t at = text.find(from);
        EXPECT_NE(at, std::string::npos) << from;
        return at == std::string::npos ? text : text.replace(at, from.size(), to);
    }

    struct Pair
    {
        le::Session session;
        std::shared_ptr<const le::liberty::CompiledLibraries> loaded;

        Pair(const std::string &low, const std::string &high)
        {
            le::ext::register_all();
            le::ext::WriteView view = session.write("library");
            std::vector<le::liberty::Result<le::liberty::BuildResult>> builds;
            const std::vector<std::string> files{"low.lib", "high.lib"};
            builds.push_back(le::liberty::build_text(low, files[0]));
            builds.push_back(le::liberty::build_text(high, files[1]));
            EXPECT_TRUE(le::liberty::load_libraries(view, std::move(builds), files));
            loaded = le::liberty::CompiledLibraries::compile(view.root(), nullptr, true);
        }
        Pair(const VoltageLibrary &low, const VoltageLibrary &high) : Pair(test::text_of(low), test::text_of(high)) {}
        Result<std::shared_ptr<const InterpolatedCell>> at(const std::string &cell, double volts, Method method, double margin = 0) const
        {
            return InterpolatedCell::make(cell, {.below = loaded->library("low"), .above = loaded->library("high"), .volts = volts, .volts_below = 0.8, .volts_above = 1.0, .method = method, .margin = margin});
        }
        std::string refused(const std::string &cell) const
        {
            const auto made = at(cell, 0.9, Method::LINEAR);
            return made ? "" : made.error().id + " " + made.error().text;
        }
    };
    const VoltageLibrary low{.name = "low", .volts = 0.8, .delay = 100, .slew = 60, .table = 20, .setup = 30, .capacitance = 1}, high{.name = "high", .volts = 1.0, .delay = 64, .slew = 40, .table = 10, .setup = 10, .capacitance = 2};
}

TEST(InterpolatedCell, ValuesByHand)
{
    const Pair p(low, high);
    const auto linear = *p.at("INV", 0.85, Method::LINEAR), log = *p.at("INV", 0.9, Method::LOG), late = *p.at("INV", 0.9, Method::LOG, 0.1), early = *p.at("INV", 0.9, Method::LOG, -0.05);
    const auto value = [](const InterpolatedCell &cell, Kind kind, le::liberty::TableArgs args = {}) { return cell.cell().arcs[0].table(kind)->lookup(args) * 1e12; };
    EXPECT_NEAR(value(*linear, Kind::CELL_FALL), 91, 1e-9);
    EXPECT_NEAR(value(*linear, Kind::RISE_TRANSITION), 55, 1e-9);
    EXPECT_NEAR(value(*log, Kind::CELL_FALL), 80, 1e-9); // sqrt(100 * 64)
    EXPECT_NEAR(value(*late, Kind::CELL_FALL), 88, 1e-9);
    EXPECT_NEAR(value(*early, Kind::CELL_FALL), 76, 1e-9);
    EXPECT_NEAR(value(*late, Kind::FALL_TRANSITION), 1.1 * std::sqrt(2400), 1e-9);
    // Between the points, and past them.
    EXPECT_NEAR(value(*linear, Kind::CELL_RISE, {.input_transition = 10e-12, .output_load = 1e-15}), 17.5, 1e-9);
    EXPECT_NEAR(value(*linear, Kind::CELL_RISE, {.input_transition = 55e-12, .output_load = 5e-15}), 17.5 * 3, 1e-9);
    EXPECT_NEAR(value(*linear, Kind::CELL_RISE, {.input_transition = 190e-12, .output_load = 1e-15}), 17.5 * 5, 1e-9);
    // A pin's capacitance and a setup time are linear, and have no margin.
    const le::liberty::CompiledCell &cell = late->cell();
    EXPECT_NEAR(cell.pins[static_cast<std::size_t>(cell.pin("A"))].rise_capacitance, 1.5e-15, 1e-24);
    const auto dff = *p.at("DFF", 0.9, Method::LOG, 0.1);
    double setup = 0;
    for (const le::liberty::CompiledArc &arc : dff->cell().arcs)
        if (arc.timing_type == le::LibertyTimingType::SETUP_RISING)
            setup = arc.table(Kind::RISE_CONSTRAINT)->lookup({});
    EXPECT_NEAR(setup, 20e-12, 1e-21);
    // Its supplies are at the voltage; those that are the same in both stay.
    EXPECT_NEAR(*cell.pg_pins[0].voltage, 0.9, 1e-12);
    EXPECT_NEAR(*cell.pg_pins[2].voltage, 0, 1e-12);
    EXPECT_NEAR(*dff->cell().pg_pins[1].voltage, 1.8, 1e-12);
    EXPECT_EQ(&linear->below(), p.loaded->library("low")->cell("INV"));
}

TEST(InterpolatedCell, ADelayLessThanNothing)
{
    VoltageLibrary a = low, b = high;
    a.delay = -10;
    b.delay = -20;
    const Pair p(a, b);
    // Linear where a logarithm has no meaning; a margin always goes to the safe side.
    const auto fall = [&](double margin) { return (*p.at("INV", 0.9, Method::LOG, margin))->cell().arcs[0].table(Kind::CELL_FALL)->lookup({}) * 1e12; };
    EXPECT_NEAR(fall(0), -15, 1e-9);
    EXPECT_NEAR(fall(0.1), -13.5, 1e-9);
    EXPECT_NEAR(fall(-0.1), -16.5, 1e-9);
}

TEST(InterpolatedCell, TablesWithOtherPoints)
{
    // The second library's tables start later and have the variables the other way around.
    const std::string grid = R"(lu_table_template (grid) { variable_1 : input_net_transition; variable_2 : total_output_net_capacitance; index_1 ("10, 100"); index_2 ("1, 5"); })";
    const Pair p(test::text_of(low), changed(test::text_of(high), grid, R"(lu_table_template (grid) { variable_1 : total_output_net_capacitance; variable_2 : input_net_transition; index_1 ("2, 6"); index_2 ("20, 80"); })"));
    const auto made = *p.at("INV", 0.85, Method::LINEAR);
    const auto table = [](const le::liberty::CompiledCell &cell) { return cell.arcs[0].table(Kind::CELL_RISE); };
    ASSERT_EQ(table(made->cell())->dimensions(), 2u);
    EXPECT_EQ(table(made->cell())->axis(0).size(), 4u);
    for (const double slew : {5e-12, 10e-12, 15e-12, 47e-12, 90e-12, 150e-12})
        for (const double farads : {0.5e-15, 1.5e-15, 4e-15, 5.5e-15, 9e-15})
        {
            const le::liberty::TableArgs args{.input_transition = slew, .output_load = farads};
            EXPECT_NEAR(table(made->cell())->lookup(args), 0.75 * table(made->below())->lookup(args) + 0.25 * table(made->above())->lookup(args), 1e-22) << slew << " " << farads;
        }
}

TEST(InterpolatedCell, NotOfCellsThatArentAlike)
{
    const std::string a = test::text_of(low), b = test::text_of(high);
    EXPECT_EQ(Pair(a, b).refused("INV"), "");
    const std::string none = Pair(a, b).refused("XYZ");
    EXPECT_TRUE(none.starts_with("STA-UPF-021") && none.contains("only one")) << none;
    EXPECT_TRUE(Pair(a, changed(b, "nom_process : 1;", "nom_process : 1; slew_lower_threshold_pct_rise : 10;")).refused("INV").contains("thresholds"));
    EXPECT_TRUE(Pair(a, changed(b, "timing_sense : negative_unate;", "timing_sense : positive_unate;")).refused("INV").contains("only the first has its"));
    EXPECT_TRUE(Pair(a, changed(b, "        fall_transition (scalar) { values (\"40\"); }\n", "")).refused("INV").contains("other tables"));
    // A delay by something that timing has no value for isn't left out silently.
    EXPECT_TRUE(Pair(changed(a, "variable_2 : total_output_net_capacitance;", "variable_2 : output_net_length;"), b).refused("INV").contains("other tables"));
    EXPECT_TRUE(Pair(a, changed(b, "pin (A) {", "pin (B) { direction : input; }\n    pin (A) {")).refused("INV").contains("other pins"));
}
