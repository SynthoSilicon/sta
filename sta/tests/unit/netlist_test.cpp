// The flat netlist (STA-020, plan §5.2): flattening and merged nets on the
// hier fixture, leaves and black boxes, name lookups, occurrences, Placement
// mapping, the connectivity checks and the engine's lazy relink.

#include "engine/engine.hpp"
#include "liberty/store.hpp"
#include "model/analysis.hpp"
#include "netlist/flat_netlist.hpp"

#include "design_fixture.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using sta::netlist::FlatNetlist;
    using sta::netlist::Index;
    using sta::netlist::none;

    using sta::test::DesignFixture;
    using Fixture = DesignFixture;

    std::vector<std::string> instance_names(const FlatNetlist &netlist, const std::vector<Index> &indices)
    {
        std::vector<std::string> out;
        for (Index i : indices)
            out.push_back(netlist.instances()[i].name);
        return out;
    }

    sta::util::Pattern pattern(std::string_view text, bool regexp = false) { return *sta::util::Pattern::make(text, regexp); }
}

// hier: seven leaves under four hierarchical occurrences (mid twice), with
// full names, and nets merged across the hierarchy.
TEST(Netlist, HierFlattens)
{
    Fixture f("hier");
    auto linked = f.link();
    ASSERT_TRUE(linked) << linked.error().text;
    const FlatNetlist &n = **linked;
    EXPECT_EQ(n.top_name(), "hier");
    EXPECT_EQ(n.stats().instances, 7u);
    EXPECT_EQ(n.stats().hier_instances, 4u);
    EXPECT_EQ(n.stats().black_boxes, 0u);
    EXPECT_EQ(n.stats().ports, 4u);
    std::vector<std::string> names;
    for (const auto &instance : n.instances())
        names.push_back(instance.name);
    EXPECT_EQ(names, (std::vector<std::string>{"u_mid1/u_leaf/u_inv", "u_mid1/u_leaf/u_ff", "u_mid1/u_buf", "u_mid2/u_leaf/u_inv",
                                               "u_mid2/u_leaf/u_ff", "u_mid2/u_buf", "u_out"}));
    // Every leaf is bound, with one pin per Liberty signal pin.
    for (const auto &instance : n.instances())
    {
        ASSERT_NE(instance.cell, nullptr) << instance.name;
        EXPECT_EQ(instance.library, 0);
        std::size_t signal = 0;
        for (const auto &pin : instance.cell->pins)
            signal += pin.direction != le::LibertyPinDirection::INTERNAL;
        EXPECT_EQ(instance.pin_count, signal) << instance.name;
    }

    // 21 net segments merge into 9 flat nets.
    EXPECT_EQ(n.nets().size(), 9u);
    const Index m1 = n.find_net("m1");
    ASSERT_NE(m1, none);
    EXPECT_EQ(n.find_net("u_mid1/q"), m1);
    EXPECT_EQ(n.find_net("u_mid2/d"), m1);
    EXPECT_EQ(n.find_net("u_mid2/u_leaf/d"), m1);
    std::vector<std::string> pins;
    for (Index p : n.nets()[m1].pins)
        pins.push_back(n.pin_name(p));
    EXPECT_EQ(pins, (std::vector<std::string>{"u_mid1/u_buf/Z", "u_mid2/u_leaf/u_inv/A", "u_out/A"}));
    // A net inside mid is named after its highest segment.
    const Index n1 = n.find_net("u_mid1/u_leaf/q");
    ASSERT_NE(n1, none);
    EXPECT_EQ(n.nets()[n1].name, "u_mid1/n1");
    // clk reaches both flops.
    const Index clk = n.find_net("clk");
    pins.clear();
    for (Index p : n.nets()[clk].pins)
        pins.push_back(n.pin_name(p));
    EXPECT_EQ(pins, (std::vector<std::string>{"u_mid1/u_leaf/u_ff/CK", "u_mid2/u_leaf/u_ff/CK", "clk"}));
    // No connectivity problems in the fixture.
    for (const char *id : {"STA-LNK-003", "STA-LNK-004", "STA-LNK-005", "STA-LNK-006", "STA-LNK-007", "STA-LNK-008"})
        EXPECT_EQ(f.count(id), 0u) << id;
}

// Exact, glob, hierarchical and regexp lookups.
TEST(Netlist, NameLookups)
{
    Fixture f("hier");
    auto linked = f.link();
    ASSERT_TRUE(linked);
    const FlatNetlist &n = **linked;
    const Index ff2 = n.find_instance("u_mid2/u_leaf/u_ff");
    ASSERT_NE(ff2, none);
    EXPECT_EQ(n.instances()[ff2].cell->name, "DFF_X1");
    EXPECT_EQ(n.find_instance("u_mid2/u_leaf"), none);
    EXPECT_NE(n.find_hier_instance("u_mid2/u_leaf"), none);
    EXPECT_EQ(n.find_instance("nope"), none);
    const Index a = n.find_pin("u_out/A");
    ASSERT_NE(a, none);
    EXPECT_EQ(n.pins()[a].instance, n.find_instance("u_out"));
    EXPECT_EQ(n.find_pin("clk"), n.find_port("clk"));
    EXPECT_TRUE(n.pins()[n.find_port("q1")].is_port());
    EXPECT_NE(n.find_hier_pin("u_mid1/u_leaf/q"), none);
    EXPECT_EQ(n.hier_pins()[n.find_hier_pin("u_mid1/q")].net, n.find_net("m1"));

    EXPECT_EQ(instance_names(n, n.match_instances(pattern("u_mid1/*"))),
              (std::vector<std::string>{"u_mid1/u_buf", "u_mid1/u_leaf/u_ff", "u_mid1/u_leaf/u_inv"}));
    EXPECT_EQ(instance_names(n, n.match_instances(pattern("*_ff"))), (std::vector<std::string>{"u_mid1/u_leaf/u_ff", "u_mid2/u_leaf/u_ff"}));
    EXPECT_EQ(instance_names(n, n.match_instances(pattern("u_mid?/u_bu?"))), (std::vector<std::string>{"u_mid1/u_buf", "u_mid2/u_buf"}));
    EXPECT_EQ(instance_names(n, n.match_instances(pattern("u_mid2/u_\\buf"))), (std::vector<std::string>{"u_mid2/u_buf"}));
    EXPECT_EQ(instance_names(n, n.match_instances(pattern("u_out"))), (std::vector<std::string>{"u_out"}));
    EXPECT_EQ(instance_names(n, n.match_instances(pattern("u_mid[12]/u_leaf/u_inv"))),
              (std::vector<std::string>{"u_mid1/u_leaf/u_inv", "u_mid2/u_leaf/u_inv"}));
    EXPECT_EQ(instance_names(n, n.match_instances(pattern("u_mid.*u_inv", true))),
              (std::vector<std::string>{"u_mid1/u_leaf/u_inv", "u_mid2/u_leaf/u_inv"}));
    EXPECT_EQ(instance_names(n, n.match_instances(*sta::util::Pattern::make("U_OUT", false, true))), (std::vector<std::string>{"u_out"}));
    EXPECT_EQ(n.match_pins(pattern("u_mid1/u_leaf/u_ff/*")).size(), n.instances()[n.find_instance("u_mid1/u_leaf/u_ff")].pin_count);
    EXPECT_EQ(n.match_ports(pattern("q*")).size(), 2u);
    // A net matched by its name and an alias comes back once.
    const auto nets = n.match_nets(pattern("u_mid2/*"));
    EXPECT_EQ(std::ranges::count(nets, n.find_net("m1")), 1);
}

// A module instantiated twice: each occurrence has its own flat ids, and
// occurrences convert to flat ids and back, agreeing with LE's tokens.
TEST(Netlist, Occurrences)
{
    Fixture f("hier");
    auto linked = f.link();
    ASSERT_TRUE(linked);
    const FlatNetlist &n = **linked;
    le::ext::ReadView view = f.session.read();
    for (Index i = 0; i < n.instances().size(); ++i)
    {
        const auto occurrence = n.occurrence(i);
        EXPECT_EQ(n.instance(occurrence), i);
        EXPECT_EQ(view.format_token(le::ObjectId(occurrence.id), occurrence.occurrence), "instance:" + n.instances()[i].name);
    }
    const Index ff1 = n.find_instance("u_mid1/u_leaf/u_ff"), ff2 = n.find_instance("u_mid2/u_leaf/u_ff");
    EXPECT_EQ(n.instances()[ff1].instance, n.instances()[ff2].instance);
    EXPECT_EQ(n.instances_of(n.instances()[ff1].instance), (std::vector<Index>{ff1, ff2}));
    // LE's occurrence lookup gives the same flat instance.
    auto found = view.get_instance_occurrences_by_path(f.schematic, "u_mid2/u_leaf/u_ff");
    ASSERT_TRUE(found);
    ASSERT_EQ(found->size(), 1u);
    EXPECT_EQ(n.instance(found->front()), ff2);
    auto resolved = view.resolve_occurrence_token("pin:u_mid2/u_leaf/u_ff/D");
    ASSERT_TRUE(resolved) << resolved.error();
    const Index d2 = n.pin({std::get<le::PinId>(resolved->id), resolved->occurrence});
    ASSERT_NE(d2, none);
    EXPECT_EQ(n.pin_name(d2), "u_mid2/u_leaf/u_ff/D");
    for (Index p = 0; p < n.pins().size(); ++p)
        if (!n.pins()[p].is_port() && n.pins()[p].pin.valid())
            EXPECT_EQ(n.pin(n.pin_occurrence(p)), p) << n.pin_name(p);
    for (Index net = 0; net < n.nets().size(); ++net)
    {
        EXPECT_EQ(n.net(n.net_occurrence(net)), net);
        const auto occurrence = n.net_occurrence(net);
        EXPECT_EQ(view.format_token(le::ObjectId(occurrence.id), occurrence.occurrence), "net:" + n.nets()[net].name);
    }
    // A path that doesn't exist.
    EXPECT_EQ(n.hier_instance(le::Occurrence{{n.instances()[ff1].instance}}), none);
    EXPECT_EQ(n.port(view.root().get_port_by_name(f.schematic, "d")), n.find_port("d"));
}

// A module with no body and no Liberty cell is a black box; an instance of
// an unknown module is refused unless black boxes are allowed.
TEST(Netlist, BlackBoxesAndPlaceholders)
{
    Fixture f("bb", R"(module macro (a, z);
  input a;
  output z;
endmodule
module bb (a, z);
  input a;
  output z;
  wire w;
  INV_X1 u1 (.A(a), .Z(w));
  macro u_macro (.a(w), .z(z));
endmodule
)");
    auto linked = f.link();
    ASSERT_TRUE(linked) << linked.error().text;
    const FlatNetlist &n = **linked;
    EXPECT_EQ(n.stats().black_boxes, 1u);
    const Index macro = n.find_instance("u_macro");
    ASSERT_NE(macro, none);
    EXPECT_TRUE(n.instances()[macro].black_box());
    EXPECT_EQ(n.instances()[macro].pin_count, 2u);
    EXPECT_EQ(n.pins()[n.find_pin("u_macro/a")].direction, sta::netlist::PinDirection::input);
    EXPECT_EQ(n.pins()[n.find_pin("u_macro/z")].direction, sta::netlist::PinDirection::output);
    EXPECT_EQ(f.count("STA-LNK-003"), 1u);
    EXPECT_EQ(f.count("STA-LNK-006"), 0u);

    // A placeholder: an instance whose design is missing.
    {
        le::ext::WriteView view = f.session.write("placeholder");
        le::InstanceData data{.schematic = f.schematic, .name = "u_ghost", .reference_name = "ghost"};
        ASSERT_TRUE(view.create_instance(data));
    }
    auto refused = f.link();
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().id, "STA-LNK-002");
    EXPECT_NE(refused.error().text.find("u_ghost"), std::string::npos);
    auto allowed = f.link(true);
    ASSERT_TRUE(allowed);
    EXPECT_EQ((*allowed)->stats().black_boxes, 2u);
}

// Unconnected inputs, several drivers, no driver, and pin-name mismatches.
TEST(Netlist, ConnectivityChecks)
{
    Fixture f("bad", R"(module bad (a, z, y);
  input a;
  output z, y;
  wire floating, multi;
  INV_X1 u1 (.A(a), .Z(multi));
  INV_X1 u2 (.A(a), .Z(multi));
  BUF_X1 u3 (.A(multi), .Z(z));
  BUF_X1 u4 (.A(floating), .Z(y));
  INV_X1 u5 (.Z());
endmodule
)");
    auto linked = f.link();
    ASSERT_TRUE(linked) << linked.error().text;
    EXPECT_EQ(f.count("STA-LNK-005"), 1u);  // multi
    EXPECT_EQ(f.count("STA-LNK-006"), 1u);  // floating
    EXPECT_EQ(f.count("STA-LNK-004"), 1u);  // u5/A
    // Unconnected pins still exist, with their arcs to come.
    const FlatNetlist &n = **linked;
    EXPECT_NE(n.find_pin("u5/A"), none);
    EXPECT_EQ(n.pins()[n.find_pin("u5/A")].net, none);

    // Three-state drivers may share a net.
    Fixture t("tristate");
    ASSERT_TRUE(t.link());
    EXPECT_EQ(t.count("STA-LNK-005"), 0u);
    EXPECT_EQ(t.count("STA-LNK-006"), 0u);
}

// Placements map to flat instances by hierarchical name, else by Instance
// at the top level.
TEST(Netlist, Placements)
{
    Fixture f("hier");
    le::LayoutId layout;
    {
        le::ext::WriteView view = f.session.write("place");
        auto made = view.create_layout(le::LayoutData{.design = f.top});
        ASSERT_TRUE(made) << made.error();
        layout = *made;
        const le::Root &root = view.root();
        auto place = [&](const std::string &name, le::InstanceId instance, std::int64_t x)
        {
            le::PlacementData data{.layout = layout,
                                   .name = name,
                                   .reference_design = root.get_design_by_name(root.get_library_by_name("d_hier"), "INV_X1"),
                                   .instance = instance,
                                   .physical_only = false,
                                   .placement_status = le::PlacementStatus::PLACED,
                                   .location = le::Point{x, 0}};
            auto placed = view.create_placement(data);
            ASSERT_TRUE(placed) << placed.error();
        };
        place("u_mid2/u_leaf/u_inv", {}, 100);
        place("renamed", root.get_instance_by_name(f.schematic, "u_out"), 200);
        place("u_nowhere", {}, 300);
    }
    auto linked = f.link(false, layout);
    ASSERT_TRUE(linked) << linked.error().text;
    const FlatNetlist &n = **linked;
    EXPECT_EQ(n.stats().placed, 2u);
    const auto &inv = n.instances()[n.find_instance("u_mid2/u_leaf/u_inv")];
    ASSERT_TRUE(inv.location);
    EXPECT_EQ(inv.location->x, 100);
    EXPECT_EQ(n.placement_instance(inv.placement), n.find_instance("u_mid2/u_leaf/u_inv"));
    EXPECT_EQ(n.instances()[n.find_instance("u_out")].location->x, 200);
    EXPECT_FALSE(n.instances()[n.find_instance("u_mid1/u_leaf/u_inv")].location);
}

// The engine links lazily: once, then again only after a change, and its
// default top is the current Schematic's design.
TEST(Netlist, EngineRelinksAfterChanges)
{
    Fixture f("hier");
    le::ext::ExtensionContext ctx(f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    std::shared_ptr<const FlatNetlist> first;
    {
        le::ext::ReadView view = f.session.read();
        auto linked = engine->netlist(view);
        ASSERT_TRUE(linked) << linked.error().text;
        first = *linked;
        EXPECT_EQ(first->top(), f.top);
        EXPECT_EQ(engine->netlist(view)->get(), first.get());
    }
    {
        le::ext::WriteView view = f.session.write("rename");
        le::InstanceChanges changes;
        changes.name = "u_inverter";
        ASSERT_TRUE(view.update_instance(view.root().get_instance_by_name(f.schematic, "u_out"), changes));
    }
    le::ext::ReadView view = f.session.read();
    auto relinked = engine->netlist(view);
    ASSERT_TRUE(relinked);
    EXPECT_NE(relinked->get(), first.get());
    EXPECT_NE((*relinked)->find_instance("u_inverter"), none);
    EXPECT_EQ((*relinked)->find_instance("u_out"), none);
}

// A net an assign joins to another is one flat net with it, found by either
// name and named by its port; the engine relinks when the join changes.
TEST(Netlist, AssignedNetsAreOneNet)
{
    Fixture f("assigned", "module inner (input i, output o);\n  wire m;\n  INV_X1 u (.A(i), .Z(m));\n  assign o = m;\nendmodule\n"
                          "module assigned (input a, output x, output y);\n  wire n;\n  inner u1 (.i(a), .o(n));\n"
                          "  assign x = n;\n  assign y = n;\nendmodule\n");
    auto linked = f.link();
    ASSERT_TRUE(linked) << linked.error().text;
    const FlatNetlist &n = **linked;
    const Index net = n.find_net("n");
    ASSERT_NE(net, none);
    for (const char *name : {"x", "y", "u1/o", "u1/m"})
        EXPECT_EQ(n.find_net(name), net) << name;
    EXPECT_TRUE(n.nets()[net].name == "x" || n.nets()[net].name == "y") << n.nets()[net].name;
    std::vector<std::string> pins;
    for (Index p : n.nets()[net].pins)
        pins.push_back(n.pin_name(p));
    EXPECT_EQ(pins, (std::vector<std::string>{"u1/u/Z", "x", "y"}));

    le::ext::ExtensionContext ctx(f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    const auto same_net = [&]
    {
        le::ext::ReadView view = f.session.read();
        auto now = engine->netlist(view);
        return now && (*now)->find_net("x") == (*now)->find_net("n");
    };
    EXPECT_TRUE(same_net());
    {
        le::ext::WriteView view = f.session.write("part x from n");
        ASSERT_TRUE(view.update_net(view.root().get_net_by_name(f.schematic, "x"), {.joined_to = le::NetId{}}));
    }
    EXPECT_FALSE(same_net());
}

// sta_link's settings are StaAnalysis fields; the defaults make no object.
TEST(Netlist, LinkSettingsAreSaved)
{
    Fixture f("hier");
    {
        le::ext::WriteView view = f.session.write("link");
        ASSERT_TRUE(sta::model::set_link(view, {}, false));
        EXPECT_FALSE(sta::model::analysis_id(view.root()));
        ASSERT_TRUE(sta::model::set_link(view, f.top, true));
    }
    le::ext::ReadView view = f.session.read();
    const auto options = sta::model::options(view.root());
    EXPECT_EQ(options.top, f.top);
    EXPECT_TRUE(options.link_allow_black_boxes);
}
