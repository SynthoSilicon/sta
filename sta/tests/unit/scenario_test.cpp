// Corners, modes and scenarios (STA-040, plan §5.5).

#include "design_fixture.hpp"
#include "engine/engine.hpp"
#include "graph/timing_graph.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"

#include <gtest/gtest.h>

using sta::test::DesignFixture;

namespace
{
    const std::string corner2 = R"(library (corner2) {
  time_unit : "1ns";
  capacitive_load_unit (1, pf);
  lu_table_template (t) { variable_1 : input_net_transition; index_1 ("0.1, 0.2"); }
  cell (INV_X1) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "!A"; }
  }
  cell (INV_X2) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "!A";
      timing () { related_pin : "A"; timing_sense : negative_unate; cell_rise (t) { values ("0.1, 0.2"); } }
    }
  }
})";

    le::StaCornerId corner(le::ext::WriteView &view, const std::string &name, std::vector<std::string> libraries)
    {
        auto data = sta::model::default_corner(name);
        data.library_names = std::move(libraries);
        auto made = view.create_sta_corner(data);
        EXPECT_TRUE(made) << (made ? "" : made.error());
        return made.value_or(le::StaCornerId{});
    }
}

// The defaults in C++ match schema_ext.py's.
TEST(Scenario, DefaultsMatchTheSchema)
{
    const auto c = sta::model::default_corner("c");
    const auto p = sta::model::pvt(c);
    EXPECT_EQ(p.process, 1.0);
    EXPECT_FALSE(p.voltage);
    EXPECT_EQ(p.temperature, 25.0);
    EXPECT_TRUE(c.library_names.empty());
    const auto s = sta::model::default_scenario("s", {}, {});
    const auto a = sta::model::analyses(s);
    EXPECT_TRUE(a.setup && a.hold && a.drv && sta::model::is_active(s));
    EXPECT_FALSE(a.si || a.noise);
}

// With no scenario, the default mode, corner and scenario are made once.
TEST(Scenario, DefaultIsMadeOnFirstUse)
{
    DesignFixture f("chain");
    le::ext::WriteView view = f.session.write("t");
    EXPECT_TRUE(sta::model::scenarios(view.root()).empty());
    auto made = sta::model::ensure_scenarios(view);
    ASSERT_TRUE(made);
    ASSERT_EQ(made->size(), 1u);
    const auto &s = *view.root().get_sta_scenario(made->front());
    EXPECT_EQ(s.name, "default");
    EXPECT_EQ(view.root().get_sta_mode(s.mode)->name, "default");
    EXPECT_EQ(view.root().get_sta_corner(s.corner)->name, "default");
    auto again = sta::model::ensure_scenarios(view);
    ASSERT_TRUE(again);
    EXPECT_EQ(*again, *made);
}

// A scenario needs a mode and corner that exist; a used one can't be deleted.
TEST(Scenario, Checks)
{
    DesignFixture f("chain");
    le::ext::WriteView view = f.session.write("t");
    auto mode = sta::model::ensure_mode(view, "func");
    ASSERT_TRUE(mode);
    const le::StaCornerId slow = corner(view, "slow", {});
    auto missing = view.create_sta_scenario(sta::model::default_scenario("bad", le::StaModeId{999, 1}, slow));
    ASSERT_FALSE(missing);
    // Layout Engine refuses the dangling reference before STA's check runs.
    EXPECT_FALSE(missing.error().empty()) << missing.error();
    auto s = view.create_sta_scenario(sta::model::default_scenario("func_slow", *mode, slow));
    ASSERT_TRUE(s) << s.error();
    auto delete_mode = view.delete_sta_mode(*mode);
    ASSERT_FALSE(delete_mode);
    EXPECT_NE(delete_mode.error().find("STA-SCN-003"), std::string::npos);
    auto delete_corner = view.delete_sta_corner(slow);
    ASSERT_FALSE(delete_corner);
    EXPECT_NE(delete_corner.error().find("STA-SCN-003"), std::string::npos);
    auto bad = sta::model::default_corner("neg");
    bad.process = -1;
    EXPECT_FALSE(view.create_sta_corner(bad));
    ASSERT_TRUE(view.delete_sta_scenario(*s));
    EXPECT_TRUE(view.delete_sta_corner(slow));
}

// sta_set_active_scenarios makes exactly the named ones active; undo restores them.
TEST(Scenario, ActiveScenariosAndUndo)
{
    DesignFixture f("chain");
    {
        le::ext::WriteView view = f.session.write("setup");
        auto mode = sta::model::ensure_mode(view, "func");
        const le::StaCornerId slow = corner(view, "slow", {}), fast = corner(view, "fast", {});
        ASSERT_TRUE(view.create_sta_scenario(sta::model::default_scenario("a", *mode, slow)));
        ASSERT_TRUE(view.create_sta_scenario(sta::model::default_scenario("b", *mode, fast)));
    }
    {
        le::ext::WriteView view = f.session.write("activate");
        ASSERT_TRUE(sta::model::set_active_scenarios(view, {"b"}));
        auto unknown = sta::model::set_active_scenarios(view, {"nope"});
        ASSERT_FALSE(unknown);
        EXPECT_EQ(unknown.error().id, "STA-SCN-005");
    }
    {
        le::ext::ReadView view = f.session.read();
        const auto active = sta::model::active_scenarios(view.root());
        ASSERT_EQ(active.size(), 1u);
        EXPECT_EQ(view.root().get_sta_scenario(active[0])->name, "b");
        EXPECT_NE(sta::model::report_scenarios(view.root()).find("a                func         slow         no"), std::string::npos);
    }
    ASSERT_TRUE(f.session.write().undo());
    le::ext::ReadView view = f.session.read();
    EXPECT_EQ(sta::model::active_scenarios(view.root()).size(), 2u);
}

// Two corners with different libraries bind different cells.
TEST(Scenario, CornersBindTheirOwnLibraries)
{
    DesignFixture f("chain", {}, {corner2});
    le::ext::ExtensionContext ctx(f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    le::StaCornerId typical, other, both;
    {
        le::ext::WriteView view = f.session.write("corners");
        typical = corner(view, "typical", {"sta_tt_0p9v"});
        other = corner(view, "other", {"corner2"});
        both = corner(view, "both", {});
        auto split = sta::model::default_corner("split");
        split.early_library_names = {"corner2"};
        split.late_library_names = {"sta_tt_0p9v"};
        ASSERT_TRUE(view.create_sta_corner(split));
        auto cold = sta::model::default_corner("cold");
        cold.temperature = -40;  // any temperature is allowed
        ASSERT_TRUE(view.create_sta_corner(cold));
    }
    le::ext::ReadView view = f.session.read();
    auto t = engine->corner_binding(view, typical, true);
    auto o = engine->corner_binding(view, other, true);
    ASSERT_TRUE(t) << t.error().text;
    ASSERT_TRUE(o) << o.error().text;
    const auto g = *engine->graph(view);
    const auto u1 = g->netlist().find_instance("u1");
    ASSERT_NE((*t)->cells[u1], nullptr);
    ASSERT_NE((*o)->cells[u1], nullptr);
    EXPECT_NE((*t)->cells[u1], (*o)->cells[u1]);
    EXPECT_EQ((*o)->cells[u1]->name, (*t)->cells[u1]->name);
    // Cached until something changes; an empty list means every loaded library.
    EXPECT_EQ(engine->corner_binding(view, typical, true)->get(), t->get());
    auto b = engine->corner_binding(view, both, true);
    ASSERT_TRUE(b);
    EXPECT_EQ((*b)->cells[u1], (*t)->cells[u1]);
    const auto split = *sta::model::find_corner(view.root(), "split");
    EXPECT_EQ((*engine->corner_binding(view, split, false))->cells[u1], (*o)->cells[u1]);
    EXPECT_EQ((*engine->corner_binding(view, split, true))->cells[u1], (*t)->cells[u1]);
}

// A corner naming a library that isn't loaded is an error when it is bound.
TEST(Scenario, MissingLibrary)
{
    DesignFixture f("chain");
    le::ext::ExtensionContext ctx(f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    le::StaCornerId c;
    {
        le::ext::WriteView view = f.session.write("corner");
        c = corner(view, "c", {"nope"});
    }
    le::ext::ReadView view = f.session.read();
    auto bound = engine->corner_binding(view, c, true);
    ASSERT_FALSE(bound);
    EXPECT_EQ(bound.error().id, "STA-SCN-004");
}
