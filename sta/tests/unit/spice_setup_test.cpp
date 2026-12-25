// StaSpiceSetup and its children: the checks, undo, saving, and what one means
// at a corner (STA-080, plan §5.16.1).

#include "model/scenario.hpp"
#include "spice/setup.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <format>
#include <limits>
#include <string>
#include <unistd.h>

using le::StaSpiceSimulator;
using sta::spice::ModelFile;
using Words = std::vector<std::string>;

namespace
{
    struct SpiceSetup : ::testing::Test
    {
        le::Session session;
        le::StaSpiceSetupId setup;
        le::StaCornerId slow, fast;

        SpiceSetup()
        {
            le::ext::register_all();
            le::ext::WriteView view = session.write("setup");
            auto corner = sta::model::default_corner("slow");
            corner.temperature = 125;
            slow = made(view.create_sta_corner(corner));
            fast = made(view.create_sta_corner(sta::model::default_corner("fast")));
            le::StaSpiceSetupData data{};
            data.name = "nominal";
            data.simulator = StaSpiceSimulator::NGSPICE;
            data.cell_netlists = {"cells/a.spice", "/lib/b.spice"};
            setup = made(view.create_sta_spice_setup(data));
        }

        template <typename Id>
        static Id made(const std::expected<Id, std::string> &result)
        {
            EXPECT_TRUE(result) << (result ? "" : result.error());
            return result.value_or(Id{});
        }

        // What an edit was refused with; empty when it was made.
        template <typename Edit>
        std::string refused(Edit edit)
        {
            le::ext::WriteView view = session.write("edit");
            const auto result = edit(view);
            return result ? "" : result.error();
        }
        std::string update(const le::StaSpiceSetupChanges &changes)
        {
            return refused([&](auto &view) { return view.update_sta_spice_setup(setup, changes); });
        }
        std::string model(const std::string &file, std::optional<std::string> section = {})
        {
            return refused([&](auto &view) { return view.create_sta_spice_model({.setup = setup, .file = file, .section = section}); });
        }
        std::string corner(le::StaCornerId at, std::optional<std::string> section, std::optional<double> temperature = {})
        {
            return refused([&](auto &view) { return view.create_sta_spice_corner({.setup = setup, .corner = at, .section = section, .temperature = temperature}); });
        }
        std::string supply(const std::string &name, const std::string &node)
        {
            return refused([&](auto &view) { return view.create_sta_spice_supply({.setup = setup, .supply = name, .node = node}); });
        }
        std::string pin(const std::string &cell, const std::string &name, const std::string &port)
        {
            return refused([&](auto &view) { return view.create_sta_spice_pin_map({.setup = setup, .cell = cell, .pin = name, .spice_pin = port}); });
        }

        sta::spice::Setup at(le::StaCornerId corner)
        {
            const le::ReadView view = session.read();
            auto out = sta::spice::setup_at(view.root(), setup, corner);
            EXPECT_TRUE(out) << (out ? "" : out.error().text);
            return out.value_or(sta::spice::Setup{});
        }
        std::string setup_error()
        {
            const le::ReadView view = session.read();
            const auto out = sta::spice::setup_at(view.root(), setup, slow);
            return out ? "" : out.error().id;
        }
    };

    bool has(const std::string &message, std::string_view id, std::string_view text) { return message.contains(id) && message.contains(text); }
}

TEST_F(SpiceSetup, DefaultsAreThePlans)
{
    const auto s = at(slow);
    EXPECT_DOUBLE_EQ(s.data.step, 1e-12);
    EXPECT_DOUBLE_EQ(s.data.time_limit, 600);
    EXPECT_DOUBLE_EQ(s.data.pushout, 0.1);
    EXPECT_DOUBLE_EQ(s.data.glitch_threshold, 0.1);
    EXPECT_DOUBLE_EQ(s.data.resolution, 0.5e-12);
}

TEST_F(SpiceSetup, ValuesOutOfRangeAreRefused)
{
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    for (const double bad : {0.0, -1.0, nan, inf})
    {
        EXPECT_TRUE(has(update({.step = bad}), "STA-SPC-001", "step must be more than 0")) << bad;
        EXPECT_TRUE(has(update({.time_limit = bad}), "STA-SPC-001", "time_limit")) << bad;
        EXPECT_TRUE(has(update({.pushout = bad}), "STA-SPC-001", "pushout")) << bad;
        EXPECT_TRUE(has(update({.resolution = bad}), "STA-SPC-001", "resolution")) << bad;
    }
    for (const double bad : {0.0, 1.0, nan})
        EXPECT_TRUE(has(update({.glitch_threshold = bad}), "STA-SPC-001", "between 0 and 1")) << bad;
    EXPECT_TRUE(has(update({.cell_netlists = Words{"a", ""}}), "STA-SPC-001", "has no name"));
    EXPECT_EQ(update({.step = 2e-12, .time_limit = 5, .pushout = 0.05, .glitch_threshold = 0.2, .resolution = 1e-12}), "");
    EXPECT_DOUBLE_EQ(at(slow).data.step, 2e-12);
}

TEST_F(SpiceSetup, Commands)
{
    EXPECT_TRUE(has(update({.command = ""}), "STA-SPC-001", "command is empty"));
    EXPECT_TRUE(has(update({.command = "{sim %deck"}), "STA-SPC-001", "isn't a list"));
    EXPECT_TRUE(has(update({.command = "sim -b"}), "STA-SPC-001", "doesn't have %deck"));

    EXPECT_EQ(at(slow).command, (Words{"ngspice", "-b", "-o", "%log", "%deck"}));
    EXPECT_EQ(update({.command = "/tools/run {-x y} -out=%dir/%log %deck"}), "");
    EXPECT_EQ(at(slow).command, (Words{"/tools/run", "-x y", "-out=%dir/%log", "%deck"}));

    // Only simulators anyone can install have a command of their own.
    EXPECT_EQ(update({.simulator = StaSpiceSimulator::HSPICE}), "");
    EXPECT_EQ(at(slow).command.size(), 4u);
    EXPECT_EQ(update({.clear_command = true}), "");
    EXPECT_EQ(setup_error(), "STA-SPC-003");
    EXPECT_EQ(update({.simulator = StaSpiceSimulator::SPECTRE}), "");
    EXPECT_EQ(setup_error(), "STA-SPC-003");
    EXPECT_EQ(update({.simulator = StaSpiceSimulator::XYCE}), "");
    EXPECT_EQ(at(slow).command.front(), "Xyce");
}

TEST_F(SpiceSetup, ACommandsNamesAreReplacedOnce)
{
    EXPECT_EQ(sta::spice::command_for({"sim", "-o%log", "%deck", "%dir/%dir", "100%", "%decks"}, "/r/%log.sp", "/r/a b.log", "/r"),
              (Words{"sim", "-o/r/a b.log", "/r/%log.sp", "/r//r", "100%", "/r/%log.sps"}));
}

TEST_F(SpiceSetup, ACornersSectionAndTemperature)
{
    ASSERT_EQ(model("models/mos.lib", "tt"), "");
    ASSERT_EQ(model("/m/res.spice"), "");
    ASSERT_EQ(corner(slow, "ss", -40), "");
    const std::string mos = (std::filesystem::current_path() / "models/mos.lib").string();

    EXPECT_EQ(at(slow).models, (std::vector<ModelFile>{{mos, "ss"}, {"/m/res.spice", std::nullopt}})) << "a file read whole has no section to replace";
    EXPECT_DOUBLE_EQ(at(slow).temperature, -40);
    EXPECT_EQ(at(fast).models, (std::vector<ModelFile>{{mos, "tt"}, {"/m/res.spice", std::nullopt}}));
    EXPECT_DOUBLE_EQ(at(fast).temperature, 25);

    // Without its own, a corner has the STA corner's temperature.
    ASSERT_EQ(corner(fast, "ff"), "");
    EXPECT_EQ(at(fast).models.front().section, "ff");
    EXPECT_EQ(refused([&](auto &view) { return view.update_sta_corner(fast, {.temperature = 85}); }), "");
    EXPECT_DOUBLE_EQ(at(fast).temperature, 85);

    EXPECT_EQ(at(slow).cell_netlists, (Words{(std::filesystem::current_path() / "cells/a.spice").string(), "/lib/b.spice"}));
}

TEST_F(SpiceSetup, SuppliesAndPinMaps)
{
    ASSERT_EQ(supply("VCORE", "vdd"), "");
    ASSERT_EQ(pin("INV_X1", "A", "in"), "");
    ASSERT_EQ(pin("INV_X1", "Y", "out"), "");
    ASSERT_EQ(pin("INV_X2", "A", "in"), "");
    const auto s = at(slow);
    EXPECT_EQ(s.supply_nodes, (std::map<std::string, std::string>{{"VCORE", "vdd"}}));
    EXPECT_EQ(s.pin_maps.size(), 2u);
    EXPECT_EQ(s.pin_maps.at("INV_X1"), (std::map<std::string, std::string>{{"A", "in"}, {"Y", "out"}}));
}

TEST_F(SpiceSetup, BadAndRepeatedChildrenAreRefused)
{
    EXPECT_TRUE(has(model(""), "STA-SPC-001", "needs a file"));
    EXPECT_TRUE(has(model("m.lib", "t t"), "STA-SPC-001", "one word"));
    EXPECT_TRUE(has(model("m.lib", ""), "STA-SPC-001", "one word"));
    EXPECT_NE(corner({}, "ss"), "");
    EXPECT_TRUE(has(corner(slow, "s s"), "STA-SPC-001", "one word"));
    EXPECT_TRUE(has(corner(slow, "ss", -300), "STA-SPC-001", "absolute zero"));
    ASSERT_EQ(corner(slow, "ss"), "");
    EXPECT_TRUE(has(corner(slow, "ff"), "STA-SPC-001", "already has corner slow"));
    EXPECT_TRUE(has(supply("", "vdd"), "STA-SPC-001", "one word each"));
    EXPECT_TRUE(has(supply("VDD", "v dd"), "STA-SPC-001", "one word each"));
    ASSERT_EQ(supply("VDD", "vdd"), "");
    EXPECT_TRUE(has(supply("VDD", "vpwr"), "STA-SPC-001", "already has a node for supply VDD"));
    EXPECT_TRUE(has(pin("INV_X1", "", "a"), "STA-SPC-001", "one word each"));
    ASSERT_EQ(pin("INV_X1", "A", "a"), "");
    EXPECT_TRUE(has(pin("INV_X1", "A", "b"), "STA-SPC-001", "already maps pin A of INV_X1"));

    // Another setup is separate; the same name isn't.
    EXPECT_NE(refused([&](auto &view) { le::StaSpiceSetupData d{}; d.name = "nominal"; return view.create_sta_spice_setup(d); }), "");
    ASSERT_EQ(refused([&](auto &view) -> std::expected<le::StaSpiceCornerId, std::string>
                      {
                          le::StaSpiceSetupData d{};
                          d.name = "other";
                          const auto other = view.create_sta_spice_setup(d);
                          if (!other)
                              return std::unexpected(other.error());
                          return view.create_sta_spice_corner({.setup = *other, .corner = slow, .section = "ff", .temperature = {}});
                      }),
              "");
    EXPECT_EQ(at(slow).data.name, "nominal");
}

TEST_F(SpiceSetup, UpdatesHaveTheSameChecks)
{
    ASSERT_EQ(corner(slow, "ss"), "");
    ASSERT_EQ(corner(fast, "ff"), "");
    ASSERT_EQ(supply("VDD", "vdd"), "");
    ASSERT_EQ(supply("VSS", "vss"), "");
    ASSERT_EQ(pin("INV", "A", "a"), "");
    ASSERT_EQ(pin("INV", "B", "b"), "");
    ASSERT_EQ(model("m.lib", "tt"), "");
    le::StaSpiceCornerId c;
    le::StaSpiceSupplyId s;
    le::StaSpicePinMapId p;
    le::StaSpiceModelId m;
    {
        const le::ReadView view = session.read();
        c = view.root().get_sta_spice_setup_corners(setup)[1];
        s = view.root().get_sta_spice_setup_supplies(setup)[1];
        p = view.root().get_sta_spice_setup_pin_maps(setup)[1];
        m = view.root().get_sta_spice_setup_models(setup)[0];
    }
    EXPECT_TRUE(has(refused([&](auto &v) { return v.update_sta_spice_corner(c, {.corner = slow}); }), "STA-SPC-001", "already has corner slow"));
    EXPECT_EQ(refused([&](auto &v) { return v.update_sta_spice_corner(c, {.corner = fast, .clear_section = true}); }), "") << "its own corner";
    EXPECT_TRUE(has(refused([&](auto &v) { return v.update_sta_spice_supply(s, {.supply = "VDD"}); }), "STA-SPC-001", "already has"));
    EXPECT_EQ(refused([&](auto &v) { return v.update_sta_spice_supply(s, {.node = "gnd"}); }), "");
    EXPECT_TRUE(has(refused([&](auto &v) { return v.update_sta_spice_pin_map(p, {.pin = "A"}); }), "STA-SPC-001", "already maps"));
    EXPECT_EQ(refused([&](auto &v) { return v.update_sta_spice_pin_map(p, {.spice_pin = "bb"}); }), "");
    EXPECT_TRUE(has(refused([&](auto &v) { return v.update_sta_spice_model(m, {.file = ""}); }), "STA-SPC-001", "needs a file"));
    EXPECT_EQ(refused([&](auto &v) { return v.update_sta_spice_model(m, {.clear_section = true}); }), "");
    EXPECT_FALSE(at(slow).models.front().section) << "read whole now, whatever the corner's section";
}

TEST_F(SpiceSetup, ACornerItNamesCantBeDeleted)
{
    ASSERT_EQ(corner(slow, "ss"), "");
    const auto remove = [&] { return refused([&](auto &view) { return view.delete_sta_corner(slow); }); };
    EXPECT_TRUE(has(remove(), "STA-SPC-002", "SPICE setup nominal has corner slow"));
    ASSERT_EQ(refused([&](auto &view) { return view.delete_sta_spice_setup(setup); }), "");
    EXPECT_EQ(setup_error(), "STA-SPC-008");
    EXPECT_EQ(remove(), "") << "the setup took its corners with it";
}

TEST_F(SpiceSetup, UndoAndSaving)
{
    ASSERT_EQ(model("/m/mos.lib", "tt"), "");
    ASSERT_EQ(corner(slow, "ss", -40), "");
    ASSERT_EQ(supply("VDD", "vdd"), "");
    ASSERT_EQ(pin("INV_X1", "A", "in"), "");
    ASSERT_EQ(update({.command = "sim %deck", .options = Words{".option a=1", ".option b"}}), "");
    const auto before = at(slow);

    ASSERT_EQ(refused([&](auto &view) { return view.delete_sta_spice_setup(setup); }), "");
    ASSERT_TRUE(session.write().undo());
    EXPECT_EQ(at(slow).models, before.models);
    EXPECT_EQ(at(slow).pin_maps, before.pin_maps);

    const auto path = (std::filesystem::temp_directory_path() / std::format("sta_spice_setup_{}.led", getpid())).string();
    ASSERT_TRUE(session.write().write_db(path));
    le::Session reopened;
    const auto read = reopened.write().read_db(path);
    std::filesystem::remove(path);
    ASSERT_TRUE(read) << read.error();
    const le::ReadView view = reopened.read();
    const auto found = sta::spice::find_setup(view.root(), "nominal");
    ASSERT_TRUE(found);
    EXPECT_FALSE(sta::spice::find_setup(view.root(), "other"));
    const auto after = sta::spice::setup_at(view.root(), *found, view.root().get_sta_corner_by_name("slow"));
    ASSERT_TRUE(after) << after.error().text;
    EXPECT_EQ(after->command, before.command);
    EXPECT_EQ(after->cell_netlists, before.cell_netlists);
    EXPECT_EQ(after->models, before.models);
    EXPECT_EQ(after->temperature, before.temperature);
    EXPECT_EQ(after->supply_nodes, before.supply_nodes);
    EXPECT_EQ(after->pin_maps, before.pin_maps);
    EXPECT_EQ(after->data.options, before.data.options);
    EXPECT_EQ(after->data.simulator, before.data.simulator);
}
