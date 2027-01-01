// The library that times a cell at its supplies' voltages (plan §5.11.4).

#include "engine/engine.hpp"
#include <le/liberty.hpp>
#include "model/voltage_model.hpp"
#include "results/voltage_models.hpp"
#include "upf/library_choice.hpp"
#include "voltage_library.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <format>
#include <string>
#include <vector>

namespace
{
    using namespace sta;
    using power::LibraryChooser;
    using test::VoltageLibrary;

    struct Fixture
    {
        le::Session session;
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        std::vector<std::string> names{"low", "mid", "high"};
        delaycalc::VoltagePlace place; // the last one

        Fixture()
        {
            le::ext::register_all();
            load({.name = "low", .volts = 0.8, .delay = 100});
            load({.name = "mid", .volts = 0.9, .delay = 70});
            load({.name = "high", .volts = 1.0, .delay = 50});
        }
        void load(const VoltageLibrary &l)
        {
            le::ext::WriteView view = session.write("library");
            std::vector<le::liberty::Result<le::liberty::BuildResult>> builds;
            const std::vector<std::string> files{l.name + ".lib"};
            builds.push_back(le::liberty::build_text(test::text_of(l), files.front()));
            ASSERT_TRUE(le::liberty::load_libraries(view, std::move(builds), files));
        }
        void analyze()
        {
            const std::vector<std::string> args{"-libraries", "low mid high"};
            const auto done = results::analyze_voltage_scaling(ctx, *engine(ctx), args);
            ASSERT_TRUE(done) << done.error().text;
        }
        // The library, or both and the voltage, or the error.
        std::string choose(const std::string &cell, const power::PinVolts &volts, bool interpolate = true, bool late = true, bool nearest = false)
        {
            const le::ext::ReadView view = session.read();
            const auto loaded = engine(ctx)->libraries(view.root());
            std::vector<const le::liberty::CompiledLibrary *> libraries;
            for (const std::string &name : names)
                libraries.push_back(loaded->library(name));
            LibraryChooser chooser(view.root(), *loaded, libraries, late, interpolate);
            const auto &made = chooser.choose(*loaded->library("low")->cell(cell), volts, nearest);
            EXPECT_EQ(&made, &chooser.choose(*loaded->library("low")->cell(cell), volts, nearest));
            if (!made)
                return made.error().id + " " + made.error().text;
            if (!made->place)
                return made->library ? made->library->name() : "none";
            place = *made->place;
            EXPECT_EQ(place.below, made->library);
            return std::format("{} {} {:g}", place.below->name(), place.above->name(), place.volts);
        }
    };
}

TEST(LibraryChoice, TheOneOfItsVoltages)
{
    Fixture f;
    // INV has VDD, VPW and VSS; DFF has VDD, VIO and VSS.
    EXPECT_EQ(f.choose("INV", {0.9, 0.9, 0.0}), "mid");
    EXPECT_EQ(f.choose("INV", {0.9995, std::nullopt, 0.0}), "high");
    EXPECT_EQ(f.choose("INV", {std::nullopt, std::nullopt, std::nullopt}), "low") << "the corner's first";
    EXPECT_EQ(f.choose("DFF", {1.0, 1.8, 0.0}), "high");
    // Every supply has to fit.
    EXPECT_TRUE(f.choose("DFF", {1.0, 1.2, 0.0}).starts_with("STA-UPF-021"));
    EXPECT_TRUE(f.choose("INV", {0.9, 1.0, 0.0}).starts_with("STA-UPF-021"));
    EXPECT_TRUE(f.choose("INV", {0.9, 0.9, 0.1}).starts_with("STA-UPF-021"));
    f.names = {"mid"};
    EXPECT_TRUE(f.choose("INV", {0.8, 0.8, 0.0}).starts_with("STA-UPF-021")) << "a library that isn't the corner's";
}

TEST(LibraryChoice, BetweenTwoOnlyWithAModel)
{
    Fixture f;
    const std::string exact = f.choose("INV", {0.85, 0.85, 0.0}, false);
    EXPECT_TRUE(exact.starts_with("STA-UPF-021")) << exact;
    EXPECT_NE(exact.find("low (0.8/0.8/0 V), mid (0.9/0.9/0 V), high (1/1/0 V)"), std::string::npos) << exact;
    EXPECT_NE(f.choose("INV", {0.85, 0.85, 0.0}).find("no voltage model"), std::string::npos);
    f.analyze();
    EXPECT_EQ(f.choose("INV", {0.85, 0.85, 0.0}, false), exact);
    // Leaving one out measured a gap of 0.2 V.
    EXPECT_EQ(f.choose("INV", {0.85, 0.85, 0.0}), "low mid 0.85");
    const double late = f.place.margin;
    EXPECT_EQ(f.choose("INV", {0.85, 0.85, 0.0}, true, false), "low mid 0.85");
    {
        const le::ext::ReadView view = f.session.read();
        const le::StaVoltageModelData &model = *view.root().get_sta_voltage_model(model::voltage_models(view.root()).front());
        EXPECT_EQ(late, model.late_margin);
        EXPECT_EQ(f.place.margin, -model.early_margin);
        EXPECT_GT(model.early_margin, 0) << "delay is convex in voltage";
        EXPECT_EQ(f.place.method, model.method);
        EXPECT_EQ(f.place.volts_below, 0.8);
        EXPECT_EQ(f.place.volts_above, 0.9);
    }
    EXPECT_EQ(f.choose("DFF", {0.93, 1.8, 0.0}), "mid high 0.93");
    EXPECT_EQ(f.choose("INV", {0.9, 0.9, 0.0}), "mid");
    EXPECT_NE(f.choose("INV", {1.05, 1.05, 0.0}).find("outside"), std::string::npos);
    EXPECT_TRUE(f.choose("DFF", {0.85, 1.2, 0.0}).starts_with("STA-UPF-021")) << "not the libraries' second supply";
    EXPECT_NE(f.choose("INV", {0.85, 0.95, 0.0}).find("at one voltage"), std::string::npos);
}

TEST(LibraryChoice, ModelsThatCantBeUsed)
{
    Fixture f;
    f.analyze();
    f.names = {"low", "mid"};
    EXPECT_NE(f.choose("INV", {0.85, 0.85, 0.0}).find("isn't one of the corner's"), std::string::npos);
    f.names = {"low", "mid", "high"};
    ASSERT_EQ(f.choose("INV", {0.85, 0.85, 0.0}), "low mid 0.85");
    f.load({.name = "mid", .volts = 0.9, .delay = 71}); // other contents
    const std::string changed = f.choose("INV", {0.85, 0.85, 0.0});
    EXPECT_NE(changed.find("SHA-256"), std::string::npos) << changed;
}

TEST(LibraryChoice, TheNearestForAnException)
{
    Fixture f;
    f.analyze();
    const auto nearest = [&](const std::string &cell, const power::PinVolts &volts) { return f.choose(cell, volts, true, true, true); };
    EXPECT_EQ(nearest("INV", {0.9, 0.9, 0.0}), "mid");
    EXPECT_EQ(nearest("INV", {0.86, 0.86, 0.0}), "mid") << "not interpolated";
    EXPECT_EQ(nearest("INV", {0.85, 0.85, 0.0}), "low") << "as near: the first";
    EXPECT_EQ(nearest("INV", {3, 3, 0.0}), "high");
    EXPECT_EQ(nearest("INV", {std::nullopt, 0.97, 0.0}), "high");
    // The largest difference counts: 0.1 V twice is nearer than 0 and 0.2 V.
    EXPECT_EQ(nearest("INV", {1.0, 0.8, 0.0}), "mid");
    // Its second supply is as far off in all: then the sum.
    EXPECT_EQ(nearest("DFF", {0.98, 1.2, 0.0}), "high");
    // An exact one that is later goes first, and the chooser keeps the two kinds of answer apart.
    const le::ext::ReadView view = f.session.read();
    const auto loaded = engine(f.ctx)->libraries(view.root());
    LibraryChooser chooser(view.root(), *loaded, {loaded->library("low"), loaded->library("mid")}, true, false);
    const le::liberty::CompiledCell &inv = *loaded->library("low")->cell("INV");
    ASSERT_TRUE(chooser.choose(inv, {0.86, 0.86, 0.0}, true));
    EXPECT_TRUE(chooser.choose(inv, {0.86, 0.86, 0.0}, true)->nearest);
    EXPECT_FALSE(chooser.choose(inv, {0.86, 0.86, 0.0}));
    EXPECT_FALSE(chooser.choose(inv, {0.9, 0.9, 0.0}, true)->nearest);
}
