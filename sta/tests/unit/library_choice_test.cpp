// The library that times a cell at its supplies' voltages (plan §5.11.4).

#include "engine/engine.hpp"
#include "liberty/store.hpp"
#include "upf/library_choice.hpp"
#include "voltage_library.hpp"

#include <gtest/gtest.h>

#include <algorithm>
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
            std::vector<liberty::Result<liberty::BuildResult>> builds;
            const std::vector<std::string> files{l.name + ".lib"};
            builds.push_back(liberty::build_text(test::text_of(l), files.front()));
            ASSERT_TRUE(liberty::load_libraries(view, std::move(builds), files));
        }
        // The library, or the error.
        std::string choose(const std::string &cell, const power::PinVolts &volts)
        {
            const le::ext::ReadView view = session.read();
            const auto loaded = engine(ctx)->libraries(view.root());
            std::vector<const liberty::CompiledLibrary *> libraries;
            for (const std::string &name : names)
                libraries.push_back(loaded->library(name));
            LibraryChooser chooser(libraries);
            const auto &made = chooser.choose(*loaded->library("low")->cell(cell), volts);
            EXPECT_EQ(&made, &chooser.choose(*loaded->library("low")->cell(cell), volts));
            if (!made)
                return made.error().id + " " + made.error().text;
            return *made ? (*made)->name() : "none";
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
    const std::string other = f.choose("INV", {0.85, 0.85, 0.0});
    EXPECT_NE(other.find("VDD at 0.85 V, VPW at 0.85 V, VSS at 0 V: there are low (0.8/0.8/0 V), mid (0.9/0.9/0 V), high (1/1/0 V)"), std::string::npos) << other;
    f.names = {"mid"};
    EXPECT_TRUE(f.choose("INV", {0.8, 0.8, 0.0}).starts_with("STA-UPF-021")) << "a library that isn't the corner's";
}
