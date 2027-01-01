// What comes out of a gate when a glitch goes in (plan §5.10.4), against the stage's equation
// worked out in small steps.

#include "si/gate_glitch.hpp"
#include "staged_library.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <numeric>

namespace
{
    using namespace sta::si;
    using sta::test::SimpleStage;

    constexpr double ns = 1e-9, pf = 1e-12;
    constexpr Rails rails{0, 0.9};

    struct Library
    {
        sta::test::DesignFixture f;
        const le::liberty::CompiledLibrary *lib;
        explicit Library(const std::string &text, const char *name = "sta_tt_0p9v") : f("chain", {}, {text}), lib(f.libraries->library(name)) { EXPECT_TRUE(lib); }
        const le::liberty::CompiledArc &arc(const char *cell) const { return lib->cell(cell)->arcs.at(0); }
    };

    std::optional<GateGlitches> through(const le::liberty::CompiledArc &arc, const GlitchWave &in, bool high, double load = 0.005 * pf, Rails at = rails)
    {
        return through_arc(arc, in, high, at, [&](bool) { return load; });
    }

    // The voltage at an input held high or low, time in ns.
    std::function<double(double)> input(const GlitchWave &wave, bool high)
    {
        return [&wave, high](double t) { return high ? 0.9 - volts_at(wave, t * ns) : volts_at(wave, t * ns); };
    }
}

TEST(GlitchWave, ShapesAndSums)
{
    const GlitchWave a = triangle(0.4, 1), b = triangle(0.2, 3);
    EXPECT_EQ(glitch_shape(a).height, 0.4);
    EXPECT_NEAR(glitch_shape(a).width, 1, 1e-12);
    EXPECT_EQ(glitch_shape(a).peak_time, 0);
    EXPECT_EQ(glitch_shape({}).height, 0);
    EXPECT_EQ(glitch_shape({{0, -1}, {1, -2}}).height, 0);
    EXPECT_NEAR(volts_at(a, 0.25), 0.3, 1e-12);
    EXPECT_EQ(volts_at(a, 1.5), 0);
    const GlitchWave both = sum(a, b), over = envelope(a, b);
    for (double t = -4; t <= 4; t += 0.05)
    {
        EXPECT_NEAR(volts_at(both, t), volts_at(a, t) + volts_at(b, t), 1e-12) << t;
        EXPECT_GE(volts_at(over, t), std::max(volts_at(a, t), volts_at(b, t)) - 1e-12) << t;
        EXPECT_LE(volts_at(over, t), 0.4);
    }
}

TEST(GlitchWave, ThinnedStaysNear)
{
    GlitchWave wave;
    for (int i = 0; i <= 1000; ++i)
        wave.emplace_back(i * 0.01, std::sin(i * 0.01) * std::exp(-i * 0.003));
    const GlitchWave less = thinned(wave, 0.001);
    EXPECT_LT(less.size(), 200u);
    EXPECT_EQ(less.front(), wave.front());
    EXPECT_EQ(less.back(), wave.back());
    for (const auto &[t, volts] : wave)
        EXPECT_NEAR(volts_at(less, t), volts, 0.00100001) << t;
    EXPECT_EQ(thinned(triangle(1, 1), 0.001), triangle(1, 1));
    EXPECT_TRUE(thinned({}, 1).empty());
}

// One stage and two, on low and high inputs, by height, width and load.
TEST(GateGlitch, FollowsTheStagesEquation)
{
    const SimpleStage stage;
    const Library lib(sta::test::staged_library({"INV_X1", "BUF_X1"}, stage));
    int passed = 0;
    for (const bool high : {false, true})
        for (const double height : {0.3, 0.45, 0.7})
            for (const double width : {0.005, 0.03, 0.2})
                for (const double load : {0.002, 0.02})
                {
                    SCOPED_TRACE(std::format("{} {} V {} ns {} pF", high ? "high" : "low", height, width, load));
                    const GlitchWave in = triangle(height, width * ns);
                    std::vector<double> times;
                    for (double t = -width; t < width + 10 * load + 0.1; t += 0.0002)
                        times.push_back(t);
                    const auto compare = [&](const GateGlitches &made, bool inverted, const std::vector<double> &expected)
                    {
                        EXPECT_FALSE(made[!inverted]);
                        ASSERT_TRUE(made[inverted]);
                        const bool out_high = high != inverted;
                        GlitchWave away;
                        for (std::size_t i = 0; i < times.size(); ++i)
                            away.emplace_back(times[i] * ns, out_high ? 0.9 - expected[i] : expected[i]);
                        const GlitchShape shape = glitch_shape(away), found = glitch_shape(*made[inverted]);
                        EXPECT_EQ(found.peak_time, 0);
                        EXPECT_NEAR(found.height, shape.height, 0.006);
                        if (shape.height > 0.05)
                        {
                            EXPECT_NEAR(found.width, shape.width, 0.02 * shape.width + 0.0003 * ns);
                            ++passed;
                        }
                    };
                    const auto one = through(lib.arc("INV_X1"), in, high, load * pf);
                    ASSERT_TRUE(one);
                    compare(*one, true, stage.output(input(in, high), times, load, high ? 0 : 0.9, 1e-5));

                    const auto two = through(lib.arc("BUF_X1"), in, high, load * pf);
                    ASSERT_TRUE(two);
                    const std::vector<double> inner = stage.output(input(in, high), times, sta::test::inner_load, high ? 0 : 0.9, 1e-5);
                    const auto middle = [&](double t)
                    {
                        const auto after = std::ranges::lower_bound(times, t);
                        if (after == times.begin() || after == times.end())
                            return after == times.end() ? inner.back() : inner.front();
                        const auto i = static_cast<std::size_t>(after - times.begin());
                        return inner[i - 1] + (inner[i] - inner[i - 1]) * (t - times[i - 1]) / (times[i] - times[i - 1]);
                    };
                    compare(*two, false, stage.output(middle, times, load, high ? 0.9 : 0, 1e-5));
                }
    EXPECT_GT(passed, 20);
}

// Of several stages the worst: a stage that isn't needed doesn't count.
TEST(GateGlitch, TheWorstOfItsStages)
{
    const Library weak(sta::test::staged_library({"INV_X1"}, {.conductance = 0.2})), strong(sta::test::staged_library({"INV_X1"}, {.conductance = 5}));
    const GlitchWave in = triangle(0.6, 0.03 * ns);
    const auto height = [&](const le::liberty::CompiledArc &arc) { return glitch_shape(*(*through(arc, in, false))[1]).height; };
    const double low = height(weak.arc("INV_X1")), most = height(strong.arc("INV_X1"));
    ASSERT_LT(low, 0.8 * most);
    le::liberty::CompiledArc arc = weak.arc("INV_X1");
    arc.ccsn_stages.push_back(strong.arc("INV_X1").ccsn_stages.front());
    EXPECT_NEAR(height(arc), most, 0.002);
    arc.ccsn_stages.back().is_needed = false;
    EXPECT_EQ(height(arc), low);
}

// Where the library doesn't say, or what it says can't be.
TEST(GateGlitch, NothingWithoutUsableData)
{
    const Library lib(sta::test::staged_library({"INV_X1"}));
    const GlitchWave in = triangle(0.6, 0.03 * ns);
    const le::liberty::CompiledArc &good = lib.arc("INV_X1");
    ASSERT_TRUE(through(good, in, true));
    EXPECT_FALSE(through(lib.arc("INV_X2"), in, true)); // no stages
    EXPECT_FALSE(through(good, in, true, 0.005 * pf, {0, 0.7})) << "tables of another supply";
    EXPECT_FALSE(through(good, in, true, 0.005 * pf, {0, 0}));
    const auto with = [&](const char *what, auto &&change)
    {
        le::liberty::CompiledArc arc = good;
        change(arc, arc.ccsn_stages.front());
        EXPECT_FALSE(through(arc, in, true)) << what;
    };
    using Arc = le::liberty::CompiledArc;
    using Stage = le::liberty::CompiledCcsnStage;
    const auto lacks = [](le::LibertyTableKind kind)
    { return [kind](Arc &, Stage &s) { std::erase_if(s.tables, [&](const le::liberty::CompiledTable &t) { return t.kind() == kind; }); }; };
    with("a pass gate", [](Arc &, Stage &s) { s.is_pass_gate = true; });
    with("only pulls up", [](Arc &, Stage &s) { s.stage_type = le::LibertyCcsnStageType::PULL_UP; });
    with("not needed", [](Arc &, Stage &s) { s.is_needed = false; });
    with("the other way", [](Arc &, Stage &s) { s.is_inverting = false; });
    with("an arc of the other sense", [](Arc &a, Stage &) { a.timing_sense = le::LibertyTimingSense::POSITIVE_UNATE; });
    with("only a last stage", [](Arc &, Stage &s) { s.kind = le::LibertyCcsnStageKind::LAST_STAGE; });
    with("no current", lacks(le::LibertyTableKind::DC_CURRENT));
    with("no rising waveforms", lacks(le::LibertyTableKind::OUTPUT_VOLTAGE_RISE));
    with("no falling waveforms", lacks(le::LibertyTableKind::OUTPUT_VOLTAGE_FALL));
}
