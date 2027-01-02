// The flat netlist (STA-020, plan §5.2): flattening and merged nets on the
// hier fixture, leaves and black boxes, name lookups, occurrences, Placement
// mapping, the connectivity checks and the engine's lazy relink.

#include "engine/engine.hpp"
#include "graph/timing_graph.hpp"
#include "liberty/store.hpp"
#include "model/analysis.hpp"
#include "netlist/flat_netlist.hpp"

#include "design_fixture.hpp"
#include "renumbered.hpp"

#include <format>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <numeric>
#include <random>
#include <set>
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
    for (Index i = 0; i < n.instances().size(); ++i)
    {
        const auto &instance = n.instances()[i];
        ASSERT_NE(instance.shape, nullptr) << instance.name;
        const auto &leaf = n.linked_cells()->leaves[i];
        EXPECT_EQ(leaf.cell, instance.shape);
        EXPECT_EQ(leaf.library, n.libraries().libraries()[0].get());
        std::size_t signal = 0;
        for (const auto &pin : instance.shape->pins)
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
    EXPECT_EQ(pins, (std::vector<std::string>{"clk", "u_mid1/u_leaf/u_ff/CK", "u_mid2/u_leaf/u_ff/CK"}));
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
    EXPECT_EQ(n.instances()[ff2].shape->name, "DFF_X1");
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

// Each look-up finds what going through every name does, in the order of names and then of
// index: with names that have slashes in them, so that one instance's pins come between
// another's, and with two of a name, where a look-up of that name gives the first.
TEST(Netlist, LookupsFindWhatASearchDoes)
{
    Fixture f("slashes", R"(
module sub (i, o);
  input i;
  output o;
  wire x;
  INV_X1 x1 (.A(i), .Z(x));
  INV_X1 B (.A(x), .Z(o));
endmodule
module slashes (d, \d/A , q, z);
  input d, \d/A ;
  output q, z;
  wire n, \s/x , \n/x , w;
  INV_X1 a (.A(d), .Z(n));
  INV_X1 \a/B (.A(n), .Z(\s/x ));
  INV_X1 \a/B/c (.A(\s/x ), .Z(\n/x ));
  INV_X1 a_1 (.A(\d/A ), .Z(w));
  sub s (.i(\n/x ), .o(q));
  sub a0 (.i(w), .o(z));
  INV_X1 \s/x1 (.A(d), .Z());
endmodule
)");
    auto linked = f.link();
    ASSERT_TRUE(linked) << linked.error().text;
    const FlatNetlist &n = **linked;
    using Named = std::vector<std::pair<std::string, Index>>;
    const auto agree = [](const char *what, Named names, const std::function<Index(std::string_view)> &find, const std::function<std::vector<Index>(const sta::util::Pattern &)> &match)
    {
        std::ranges::sort(names);
        ASSERT_FALSE(names.empty()) << what;
        std::vector<sta::util::Pattern> patterns;
        for (const char *glob : {"*", "a*", "a/*", "a/B*", "a/B/*", "*/A", "s/*", "s/x*", "?", "?/?", "[ad]*", "d/*", "a\\/B", "n/x", "zz*", "a/B/c/*", "*n*"})
            patterns.push_back(pattern(glob));
        for (const char *regexp : {"a.*", ".*/x1.*", "s/x"})
            patterns.push_back(pattern(regexp, true));
        patterns.push_back(*sta::util::Pattern::make("A/b*", false, true));
        std::size_t many = 0;
        for (const sta::util::Pattern &p : patterns)
        {
            std::vector<Index> all;
            const bool one = p.kind() == sta::util::Pattern::Kind::glob && !p.nocase() && p.text().find_first_of("*?[") == std::string::npos;
            for (const auto &[name, i] : names)
                if (p.matches(name) && std::ranges::find(all, i) == all.end() && !(one && !all.empty()))
                    all.push_back(i);
            EXPECT_EQ(match(p), all) << what << " " << p.text();
            many += all.size() > 1;
        }
        EXPECT_GT(many, 0u) << what;
        for (const auto &[name, i] : names)
            EXPECT_EQ(find(name), std::ranges::find(names, name, &Named::value_type::first)->second) << what << " " << name;
        for (const char *none_such : {"", "/", "a/", "a//A", "zz", "a/B/c/ZNN"})
            EXPECT_EQ(find(none_such), none) << what << " " << none_such;
    };
    Named instances, pins, ports, nets, hier, hier_pins;
    for (Index i = 0; i < n.instances().size(); ++i)
        instances.emplace_back(n.instances()[i].name, i);
    for (Index i = 0; i < n.pins().size(); ++i)
        (n.pins()[i].is_port() ? ports : pins).emplace_back(n.pin_name(i), i);
    for (Index i = 0; i < n.nets().size(); ++i)
    {
        nets.emplace_back(n.nets()[i].name, i);
        for (const std::string &alias : n.nets()[i].aliases)
            nets.emplace_back(alias, i);
    }
    for (Index i = 1; i < n.hier_instances().size(); ++i)
        hier.emplace_back(n.hier_instances()[i].name, i);
    for (Index i = 0; i < n.hier_pins().size(); ++i)
        hier_pins.emplace_back(n.hier_pins()[i].name, i);
    // Names there are two of, and pins between those of another instance.
    EXPECT_EQ(std::ranges::count(instances, "s/x1", &Named::value_type::first), 2);
    EXPECT_EQ(std::ranges::count(pins, "a/B/A", &Named::value_type::first), 1);
    agree("instances", instances, [&](auto name) { return n.find_instance(name); }, [&](const auto &p) { return n.match_instances(p); });
    agree("pins", pins, [&](auto name) { return name.contains('/') ? n.find_pin(name) : none; }, [&](const auto &p) { return n.match_pins(p); });
    agree("ports", ports, [&](auto name) { return n.find_port(name); }, [&](const auto &p) { return n.match_ports(p); });
    agree("nets", nets, [&](auto name) { return n.find_net(name); }, [&](const auto &p) { return n.match_nets(p); });
    agree("hierarchical instances", hier, [&](auto name) { return n.find_hier_instance(name); }, [&](const auto &p) { return n.match_hier_instances(p); });
    EXPECT_EQ(n.find_hier_pin("s/i"), std::ranges::find(hier_pins, "s/i", &Named::value_type::first)->second);
    // Each pin by its occurrence.
    for (const auto &[name, i] : pins)
        EXPECT_EQ(n.pin(n.pin_occurrence(i)), i) << name;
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
    const auto x = [&](const char *name)
    {
        le::ext::ReadView view = f.session.read();
        const le::PlacementData *placement = view.root().get_placement(n.instances()[n.find_instance(name)].placement);
        return placement ? std::optional(placement->location->x) : std::nullopt;
    };
    EXPECT_EQ(x("u_mid2/u_leaf/u_inv"), 100);
    EXPECT_EQ(n.placement_instance(inv.placement), n.find_instance("u_mid2/u_leaf/u_inv"));
    EXPECT_EQ(x("u_out"), 200);
    EXPECT_FALSE(x("u_mid1/u_leaf/u_inv"));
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

// Two cells are alike when only their names and numbers differ.
TEST(Netlist, AlikeCells)
{
    using sta::netlist::alike;
    using Cell = liberty::CompiledCell;
    using le::LibertyTableKind;
    Fixture f("hier", {}, {sta::test::sized_library("big", "X4", 0.6, 30)});
    const liberty::CompiledLibrary &small = *f.libraries->libraries()[0], &big = *f.libraries->libraries()[1];
    for (const std::string name : {"INV", "NAND2", "MUX2", "TBUF", "DFF", "DFFR", "LATCH", "ICG", "TIEHI"})
        EXPECT_TRUE(alike(*small.cell(name + "_X1"), *big.cell(name + "_X4"))) << name;
    for (const auto &[a, b] : {std::pair{"INV_X1", "BUF_X1"}, {"NAND2_X1", "NOR2_X1"}, {"DFF_X1", "LATCH_X1"}, {"DFF_X1", "DFFR_X1"}, {"TIEHI_X1", "TIELO_X1"}})
        EXPECT_FALSE(alike(*small.cell(a), *small.cell(b))) << a << " " << b;
    // Each thing the graph, a mode's arcs or the clocks are worked out from.
    const auto parse = [](const char *text) { return std::make_shared<const liberty::Function>(liberty::Function::parse(text).value()); };
    const auto alike_after = [&](const std::function<void(Cell &)> &change)
    {
        Cell other = *big.cell("NAND2_X4");
        change(other);
        const bool out = alike(*big.cell("NAND2_X4"), other);
        EXPECT_EQ(out, alike(other, *big.cell("NAND2_X4")));
        return out;
    };
    EXPECT_TRUE(alike_after(
        [](Cell &c)
        {
            c.area *= 2;
            c.pins[0].rise_capacitance = 1;
            c.pins[0].max_transition = 1;
            c.arcs[0].ocv_arc_depth = 9;
        }));
    const std::pair<const char *, std::function<void(Cell &)>> changes[] = {
        {"a pin's name", [](Cell &c) { c.pins[0].name = "other"; }},
        {"the pins' order", [](Cell &c) { std::swap(c.pins[0], c.pins[1]); }},
        {"a pin less", [](Cell &c) { c.pins.pop_back(); }},
        {"a pin's direction", [](Cell &c) { c.pins[0].direction = le::LibertyPinDirection::INOUT; }},
        {"a clock pin", [](Cell &c) { c.pins[0].is_clock = true; }},
        {"no function", [](Cell &c) { c.pins.back().function = nullptr; }},
        {"another function", [&](Cell &c) { c.pins.back().function = parse("!(A | B)"); }},
        {"a function of other pins", [&](Cell &c) { c.pins.back().function = parse("!(A & C)"); }},
        {"a three-state condition", [&](Cell &c) { c.pins.back().three_state = parse("A"); }},
        {"the kind of register", [](Cell &c) { c.register_class = le::LibertyRegisterClass::LATCH; }},
        {"a clock gate", [](Cell &c) { c.is_clock_gate = true; }},
        {"a supply pin", [](Cell &c) { c.pg_pins[0].name = "VDDX"; }},
        {"an arc less", [](Cell &c) { c.arcs.pop_back(); }},
        {"an arc's start", [](Cell &c) { c.arcs[0].from_pin = 1 - c.arcs[0].from_pin; }},
        {"an arc's end", [](Cell &c) { c.arcs[0].to_pin = 0; }},
        {"an arc's type", [](Cell &c) { c.arcs[0].timing_type = le::LibertyTimingType::THREE_STATE_ENABLE; }},
        {"an arc's sense", [](Cell &c) { c.arcs[0].timing_sense = le::LibertyTimingSense::NON_UNATE; }},
        {"an arc's condition", [](Cell &c) { c.arcs[0].when = "B"; }},
        {"an arc that only rises", [](Cell &c) { std::erase_if(c.arcs[0].tables, [](const auto &t) { return t.kind() == LibertyTableKind::CELL_FALL; }); }},
        {"an arc that only falls", [](Cell &c) { std::erase_if(c.arcs[0].tables, [](const auto &t) { return t.kind() == LibertyTableKind::CELL_RISE; }); }},
    };
    for (const auto &[what, change] : changes)
        EXPECT_FALSE(alike_after(change)) << what;
}

// An instance that gets another cell alike keeps the netlist, and so do a
// placement that moves and an option the link doesn't read. Other changes link again.
TEST(Netlist, EngineFollowsSwappedCells)
{
    Fixture f("hier", {}, {sta::test::sized_library("big", "X4", 0.6)});
    le::PlacementId placed;
    {
        le::ext::WriteView view = f.session.write("place");
        const auto layout = view.create_layout(le::LayoutData{.design = f.top}).value();
        // (Undoing one that makes a cell's design as well would link again.)
        ASSERT_TRUE(view.create_design({.library = view.root().get_design(f.top)->library, .name = "INV_X4"}));
        placed = view.create_placement({.layout = layout,
                                        .name = "u_out",
                                        .reference_design = view.root().get_design_by_name(view.root().get_library_by_name("d_hier"), "INV_X1"),
                                        .physical_only = false,
                                        .placement_status = le::PlacementStatus::PLACED,
                                        .location = le::Point{100, 0}})
                     .value();
    }
    le::ext::ExtensionContext ctx(f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    std::shared_ptr<const FlatNetlist> netlist;
    std::shared_ptr<const sta::netlist::LeafCells> cells;
    // Whether the netlist was kept. Either way it is what a new link gives.
    const auto kept = [&]
    {
        le::ext::ReadView view = f.session.read();
        const auto now = engine->netlist(view);
        const auto leaves = engine->leaf_cells(view);
        sta::Engine fresh(ctx.other("liberty").value());
        const auto linked = fresh.netlist(view);
        const auto other = fresh.leaf_cells(view);
        EXPECT_TRUE(now && leaves && linked && other);
        const bool same = now->get() == netlist.get();
        netlist = *now;
        cells = *leaves;
        EXPECT_EQ((*linked)->instances().size(), netlist->instances().size());
        for (std::size_t i = 0; i < netlist->instances().size(); ++i)
        {
            const auto &a = cells->leaves[i], &b = (*other)->leaves[i];
            EXPECT_TRUE(a.cell == b.cell && a.library == b.library && a.design == b.design) << netlist->instances()[i].name;
            EXPECT_EQ(netlist->instances()[i].placement, (*linked)->instances()[i].placement);
        }
        return same;
    };
    const auto cell = [&](const std::string &name) { return cells->leaves[netlist->find_instance(name)].cell->name; };
    EXPECT_FALSE(kept());
    EXPECT_TRUE(kept());
    const auto before = cells;
    f.swap("u_out", "INV_X4");
    EXPECT_TRUE(kept());
    EXPECT_EQ(cell("u_out"), "INV_X4");
    EXPECT_EQ(cell("u_mid1/u_leaf/u_inv"), "INV_X1");
    EXPECT_EQ(before->leaves[netlist->find_instance("u_out")].cell->name, "INV_X1") << "what was given out stays";
    ASSERT_TRUE(*f.session.write().undo());
    EXPECT_TRUE(kept());
    EXPECT_EQ(cell("u_out"), "INV_X1");
    ASSERT_TRUE(*f.session.write().redo());
    EXPECT_TRUE(kept());
    EXPECT_EQ(cell("u_out"), "INV_X4");
    // In a block used twice.
    {
        le::ext::WriteView view = f.session.write("leaf");
        const le::Root &root = view.root();
        const auto leaf = root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_hier"), "leaf"));
        f.swap(view, "u_inv", "INV_X2", leaf);
        f.swap(view, "u_ff", "DFF_X4", leaf);
    }
    EXPECT_TRUE(kept());
    for (const std::string mid : {"u_mid1", "u_mid2"})
    {
        EXPECT_EQ(cell(mid + "/u_leaf/u_inv"), "INV_X2");
        EXPECT_EQ(cell(mid + "/u_leaf/u_ff"), "DFF_X4");
    }
    // Something else about the instance.
    {
        le::ext::WriteView view = f.session.write("move");
        ASSERT_TRUE(view.update_instance(view.root().get_instance_by_name(f.schematic, "u_out"), {.location = le::Point{5, 5}}));
    }
    const auto same_cells = cells;
    EXPECT_TRUE(kept());
    EXPECT_EQ(cells, same_cells);
    // A placement: where it is, then which instance it is of.
    const auto place = [&](const le::PlacementChanges &changes)
    {
        le::ext::WriteView view = f.session.write("placement");
        ASSERT_TRUE(view.update_placement(placed, changes));
    };
    place({.location = le::Point{300, 0}});
    EXPECT_TRUE(kept());
    place({.name = "u_mid1/u_buf"});
    EXPECT_FALSE(kept());
    EXPECT_EQ(netlist->placement_instance(placed), netlist->find_instance("u_mid1/u_buf"));
    place({.physical_only = true});
    EXPECT_FALSE(kept());
    place({.location = le::Point{400, 0}});
    EXPECT_TRUE(kept());
    const auto option = [&](const char *name, const char *value)
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, name, value));
    };
    option("shared_clock_credit", "false");
    EXPECT_TRUE(kept());
    option("link_allow_black_boxes", "true");
    EXPECT_FALSE(kept());
    // Another function, and a cell no library has.
    f.swap("u_out", "BUF_X1");
    EXPECT_FALSE(kept());
    f.swap("u_out", "TOP_SECRET");
    EXPECT_FALSE(kept());
    EXPECT_EQ(cells->leaves[netlist->find_instance("u_out")].cell, nullptr);
    f.swap("u_out", "INV_X1");
    EXPECT_FALSE(kept());
}

namespace
{
    // Everything two netlists say; only `a` has deleted leaves and nets still.
    void same_netlist(const FlatNetlist &a, const FlatNetlist &b)
    {
        const sta::test::NetlistNumbers to(a);
        ASSERT_EQ(a.live_instances(), b.instances().size());
        ASSERT_EQ(to.instances.count(), b.instances().size());
        for (Index i = 0; i < a.instances().size(); ++i)
        {
            const auto &x = a.instances()[i];
            if (x.deleted())
            {
                ASSERT_TRUE(!x.shape && std::ranges::all_of(std::views::iota(x.first_pin, x.first_pin + x.pin_count), [&](Index p) { return a.pins()[p].deleted; })) << x.name;
                ASSERT_NE(a.find_instance(x.name), i);
                continue;
            }
            const auto &y = b.instances()[to.instances[i]];
            ASSERT_TRUE(x.name == y.name && x.instance == y.instance && x.hier_parent == y.hier_parent) << x.name << " " << y.name;
            ASSERT_TRUE((x.pin_count == 0 || to.pins[x.first_pin] == y.first_pin) && x.pin_count == y.pin_count && x.placement == y.placement) << x.name;
            ASSERT_TRUE(!x.shape == !y.shape && (!x.shape || sta::netlist::alike(*x.shape, *y.shape))) << x.name;
            ASSERT_EQ(to.instances.all(a.instances_of(x.instance)), b.instances_of(x.instance));
            ASSERT_EQ(a.instance(a.occurrence(i)), i);
            ASSERT_EQ(a.find_instance(x.name), i);
        }
        ASSERT_EQ(to.pins.count(), b.pins().size());
        for (Index p = 0; p < a.pins().size(); ++p)
        {
            const auto &x = a.pins()[p];
            if (x.deleted)
            {
                ASSERT_TRUE(x.net == none && x.lib_pin == -1 && !x.drives() && !x.loads()) << a.pin_name(p);
                ASSERT_NE(a.find_pin(a.pin_name(p)), p);
                continue;
            }
            const auto &y = b.pins()[to.pins[p]];
            ASSERT_TRUE(to.instances[x.instance] == y.instance && x.pin == y.pin && x.port == y.port && x.lib_pin == y.lib_pin && to.nets[x.net] == y.net && x.name == y.name &&
                        x.direction == y.direction && x.three_state == y.three_state)
                << a.pin_name(p) << " " << b.pin_name(to.pins[p]);
            ASSERT_EQ(a.find_pin(a.pin_name(p)), p);
            if (x.pin.valid())
                ASSERT_EQ(a.pin(a.pin_occurrence(p)), p);
        }
        ASSERT_EQ(a.live_nets(), b.nets().size());
        ASSERT_EQ(to.nets.count(), b.nets().size());
        for (Index i = 0; i < a.nets().size(); ++i)
        {
            const auto &x = a.nets()[i];
            if (x.deleted)
            {
                ASSERT_TRUE(x.pins.empty()) << x.name;
                ASSERT_NE(a.find_net(x.name), i);
                continue;
            }
            const auto &y = b.nets()[to.nets[i]];
            ASSERT_TRUE(x.name == y.name && x.aliases == y.aliases && x.hier == y.hier && x.net == y.net && x.segments == y.segments) << x.name << " " << y.name;
            ASSERT_TRUE(std::ranges::equal(to.pins.all(x.pins), y.pins)) << x.name;
            ASSERT_EQ(a.net(a.net_occurrence(i)), i);
            ASSERT_EQ(a.find_net(x.name), i);
        }
        ASSERT_EQ(a.pg_connections().size(), b.pg_connections().size());
        for (std::size_t i = 0; i < a.pg_connections().size(); ++i)
        {
            const auto &x = a.pg_connections()[i], &y = b.pg_connections()[i];
            ASSERT_TRUE(to.instances[x.instance] == y.instance && x.pin == y.pin && x.pg_pin == y.pg_pin && to.nets[x.net] == y.net);
        }
        ASSERT_EQ(a.hier_pins().size(), b.hier_pins().size());
        for (std::size_t i = 0; i < a.hier_pins().size(); ++i)
            ASSERT_TRUE(a.hier_pins()[i].name == b.hier_pins()[i].name && to.nets[a.hier_pins()[i].net] == b.hier_pins()[i].net);
        for (const char *glob : {"*", "u*", "b*", "u1/*", "*_z", "b1"})
        {
            const auto pattern = sta::util::Pattern::make(glob).value();
            ASSERT_EQ(to.instances.all(a.match_instances(pattern)), b.match_instances(pattern)) << glob;
            ASSERT_EQ(to.pins.all(a.match_pins(pattern)), b.match_pins(pattern)) << glob;
            ASSERT_EQ(to.nets.all(a.match_nets(pattern)), b.match_nets(pattern)) << glob;
        }
        const auto s = a.stats(), t = b.stats();
        ASSERT_TRUE(s.instances == t.instances && s.placed == t.placed && s.pins == t.pins && s.nets == t.nets && s.black_boxes == t.black_boxes);
    }

    // That Layout Engine's connectivity has the same nets: their names, their segments,
    // and which leaf pins and ports are on them.
    void same_connectivity(const le::ext::ReadView &view, const FlatNetlist &n, le::DesignId top)
    {
        // Leaves with a netlist below them, which Layout Engine doesn't know are cells.
        const le::Root &root = view.root();
        le::ConnectivityOptions options;
        for (const auto &instance : n.instances())
            if (instance.shape)
                options.leaf_designs.push_back(root.get_instance(instance.instance)->reference_design);
        std::ranges::sort(options.leaf_designs);
        options.leaf_designs.erase(std::ranges::unique(options.leaf_designs).begin(), options.leaf_designs.end());
        const auto built = view.connectivity(top, options);
        ASSERT_TRUE(built) << built.error();
        const le::FlatConnectivity &flat = **built;
        const auto live = [](const auto &of) { return static_cast<std::size_t>(std::ranges::count_if(of, [](const auto &x) { return !x.removed; })); };
        ASSERT_EQ(live(flat.leaves()), n.live_instances());
        ASSERT_EQ(live(flat.nets()), n.live_nets());
        for (Index i = 0; i < n.nets().size(); ++i)
        {
            const auto &net = n.nets()[i];
            if (net.deleted)
                continue;
            const auto same = flat.net(n.net_occurrence(i));
            ASSERT_NE(same, le::FlatConnectivity::none) << net.name;
            EXPECT_EQ(flat.net_occurrence(same), n.net_occurrence(i)) << net.name << ", not " << root.get_net(flat.net_occurrence(same).id)->name;
            std::set<le::OccurrenceOf<le::NetId>> segments, theirs;
            for (const auto &[hier, id] : net.segments)
                segments.insert({id, n.path(hier)});
            for (const auto &segment : flat.segments(same))
                theirs.insert(flat.segment_occurrence(segment));
            EXPECT_EQ(segments, theirs) << net.name;
        }
        for (Index p = 0; p < n.pins().size(); ++p)
        {
            const auto &pin = n.pins()[p];
            if (pin.deleted || (!pin.is_port() && !pin.pin.valid()))
                continue;
            const auto at = pin.is_port() ? flat.port(pin.port) : flat.pin(n.pin_occurrence(p));
            ASSERT_NE(at, le::FlatConnectivity::none) << n.pin_name(p);
            const auto net = pin.is_port() ? flat.ports()[at].net : flat.pins()[at].net;
            ASSERT_EQ(net == le::FlatConnectivity::none, pin.net == none) << n.pin_name(p);
            if (pin.net != none)
                EXPECT_EQ(flat.net_occurrence(net), n.net_occurrence(pin.net)) << n.pin_name(p);
        }
    }

    const char *const edited_text = "module inner (input i, output o);\n  wire m;\n  INV_X1 u (.A(i), .Z(m));\n  INV_X1 v (.A(m), .Z(o));\nendmodule\n"
                                    "module edited (input clk, input a, input b, output x);\n  wire n, p, q, r, s;\n  inner u1 (.i(a), .o(n));\n  inner u2 (.i(n), .o(p));\n"
                                    "  NAND2_X1 g1 (.A(n), .B(p), .Z(q));\n  NAND2_X1 g2 (.A(q), .B(b), .Z(r));\n  DFF_X1 f1 (.D(r), .CK(clk), .Q(s));\n"
                                    "  INV_X1 g3 (.A(s), .Z(x));\nendmodule\n";

    // An engine kept over edits, beside a new link after each.
    // Everything two graphs say, their levels too.
    void same_graph(const sta::graph::TimingGraph &a, const sta::graph::TimingGraph &b)
    {
        const sta::test::GraphNumbers to(a);
        const auto live = [](const auto &numbers, const auto &kept) { return numbers.live() | std::views::transform([&](Index i) -> const auto & { return kept[i]; }); };
        const auto vertex = [&](const auto &x, const auto &y) { return to.pins[x.pin] == y.pin && x.driver_side == y.driver_side && x.drives == y.drives && x.loads == y.loads; };
        ASSERT_TRUE(std::ranges::equal(live(to.vertices, a.vertices()), b.vertices(), vertex));
        ASSERT_EQ(a.live_vertices(), b.live_vertices());
        const auto edge = [&](const auto &x, const auto &y)
        {
            return to.vertices[x.from] == y.from && to.vertices[x.to] == y.to && x.kind == y.kind && x.arc == y.arc && x.latch_d_q == y.latch_d_q && x.loop_break == y.loop_break;
        };
        ASSERT_TRUE(std::ranges::equal(live(to.edges, a.edges()), b.edges(), edge));
        ASSERT_EQ(a.live_edges(), b.edges().size());
        const auto check = [&](const auto &x, const auto &y)
        { return to.vertices[x.constrained] == y.constrained && to.vertices[x.related] == y.related && to.instances[x.instance] == y.instance && x.arc == y.arc; };
        ASSERT_TRUE(std::ranges::equal(a.checks(), b.checks(), check));
        for (sta::graph::VertexId v = 0; v < a.vertices().size(); ++v)
        {
            if (to.vertices[v] == to.vertices.none)
            {
                ASSERT_TRUE(a.in_edges(v).empty() && a.out_edges(v).empty() && a.checks_at(v).empty() && !a.vertices()[v].drives && !a.vertices()[v].loads);
                continue;
            }
            const auto w = to.vertices[v];
            ASSERT_EQ(to.edges.all(a.in_edges(v)), b.in_edges(w));
            ASSERT_EQ(to.edges.all(a.out_edges(v)), b.out_edges(w));
            ASSERT_TRUE(std::ranges::equal(a.checks_at(v), b.checks_at(w)));
            ASSERT_EQ(a.level(v), b.level(w));
        }
        for (const Index p : to.pins.live())
            for (const bool driver : {false, true})
                ASSERT_EQ(to.vertices[a.vertex(p, driver)], b.vertex(to.pins[p], driver));
        ASSERT_EQ(a.level_count(), b.level_count());
        for (std::uint32_t l = 0; l < a.level_count(); ++l)
        {
            std::vector<sta::graph::VertexId> here;
            for (const auto v : a.level_vertices(l))
                if (to.vertices[v] != to.vertices.none)
                    here.push_back(to.vertices[v]);
            ASSERT_TRUE(std::ranges::equal(here, b.level_vertices(l)));
        }
        ASSERT_EQ(a.loop_breaks().size(), b.loop_breaks().size());
    }

    // That what `changes` calls the same in both graphs is.
    void only_differ(const sta::graph::TimingGraph &a, const sta::graph::TimingGraph &b, const sta::graph::GraphChanges &changes)
    {
        using sta::graph::EdgeId;
        using sta::graph::VertexId;
        const auto kept = [](std::uint32_t kept, std::size_t x, std::size_t y) { return std::min<std::size_t>({kept, x, y}); };
        const auto in = [](const auto &list, std::uint32_t i) { return std::ranges::find(list, i) != list.end(); };
        const std::size_t vertices = kept(changes.vertices, a.vertices().size(), b.vertices().size());
        const std::size_t edges = kept(changes.edges, a.edges().size(), b.edges().size());
        const FlatNetlist &m = a.netlist(), &n = b.netlist();
        const auto gone = [](const auto &list, std::uint32_t i) { return std::ranges::binary_search(list, i); };
        // Those that lead to or from a vertex in both.
        const auto shared = [&](std::vector<EdgeId> list)
        {
            std::erase_if(list, [&](EdgeId e) { return gone(changes.gone_edges, e); });
            return list;
        };
        for (VertexId v = 0; v < vertices; ++v)
        {
            ASSERT_EQ(m.pin_name(a.vertices()[v].pin), n.pin_name(b.vertices()[v].pin));
            ASSERT_EQ(shared(a.in_edges(v)), shared(b.in_edges(v)));
            if (!in(changes.drivers, v))
            {
                ASSERT_EQ(a.out_edges(v), b.out_edges(v));
                ASSERT_TRUE(std::ranges::all_of(a.out_edges(v), [&](EdgeId e) { return e < edges; }));
            }
        }
        for (EdgeId e = 0; e < edges; ++e)
        {
            ASSERT_LT(a.edges()[e].to, vertices);
            ASSERT_EQ(a.edges()[e].to, b.edges()[e].to);
            if (!in(changes.other_edges, e))
            {
                ASSERT_EQ(a.edges()[e].removed, b.edges()[e].removed);
                if (a.edges()[e].removed)
                    continue;
                ASSERT_EQ(a.edges()[e].from, b.edges()[e].from);
                ASSERT_LT(a.edges()[e].from, vertices);
            }
        }
        for (Index i = 0; i < kept(changes.instances, m.instances().size(), n.instances().size()); ++i)
            if (!gone(changes.gone_instances, i))
                ASSERT_EQ(m.instances()[i].deleted(), n.instances()[i].deleted());
        for (VertexId v = 0; v < vertices; ++v)
            if (!gone(changes.gone_vertices, v))
                ASSERT_TRUE(a.vertices()[v].drives == b.vertices()[v].drives && a.vertices()[v].loads == b.vertices()[v].loads);
        for (EdgeId e = 0; e < edges; ++e)
            if (!gone(changes.gone_edges, e))
                ASSERT_EQ(a.edges()[e].removed, b.edges()[e].removed);
        for (Index net = 0; net < kept(changes.nets, m.nets().size(), n.nets().size()); ++net)
        {
            ASSERT_EQ(m.nets()[net].net, n.nets()[net].net);
            if (in(changes.other_nets, net))
                continue;
            ASSERT_EQ(m.nets()[net].deleted, n.nets()[net].deleted);
            ASSERT_EQ(m.nets()[net].pins, n.nets()[net].pins);
            for (const Index p : m.nets()[net].pins)
                ASSERT_TRUE(p < changes.pins && m.pins()[p].pin == n.pins()[p].pin);
        }
        for (std::size_t c = 0; c < kept(changes.checks, a.checks().size(), b.checks().size()); ++c)
            ASSERT_TRUE(a.checks()[c].constrained == b.checks()[c].constrained && a.checks()[c].instance == b.checks()[c].instance && a.checks()[c].arc == b.checks()[c].arc);
    }

    struct Followed : Fixture
    {
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);
        std::shared_ptr<const FlatNetlist> last;
        // And its graph, the changes since an earlier one, and the leaves' cells bound
        // in every library and in the last one only.
        std::shared_ptr<const sta::graph::TimingGraph> graph, earlier;
        sta::graph::GraphChanges since;
        int followed_graphs = 0;
        std::vector<sta::graph::CornerBinding> bound;

        void check_graph(le::ext::ReadView &view, sta::Engine &fresh, const std::shared_ptr<const sta::netlist::LeafCells> &cells)
        {
            const auto now = engine->graph(view), built = fresh.graph(view);
            ASSERT_TRUE(now && built);
            same_graph(**now, **built);
            std::vector<const liberty::CompiledLibrary *> all;
            const auto libs = engine->libraries(view.root());
            for (const auto &library : libs->libraries())
                all.push_back(library.get());
            const std::vector<std::vector<const liberty::CompiledLibrary *>> corners{all, {all.back()}};
            auto bindings = sta::graph::bind_corners(**now, cells, corners);
            const auto changes = graph ? sta::graph::difference(*graph, **now) : std::nullopt;
            if (changes)
            {
                ++followed_graphs;
                only_differ(*graph, **now, *changes);
                since.add(*changes);
                only_differ(*earlier, **now, since);
                if (random_() % 4 == 0)
                {
                    earlier = *now;
                    since = {};
                }
                for (std::size_t c = 0; c < corners.size(); ++c)
                {
                    const auto again = sta::graph::rebind(bound[c], **now, cells, corners[c], nullptr, *changes);
                    ASSERT_TRUE(again.cells == bindings[c].cells && again.libraries == bindings[c].libraries && again.leaves == cells);
                    ASSERT_EQ(again.edge_arcs->size(), bindings[c].edge_arcs->size());
                    for (sta::graph::EdgeId e = 0; e < again.edge_arcs->size(); ++e)
                        ASSERT_TRUE((*now)->edges()[e].removed || (*again.edge_arcs)[e] == (*bindings[c].edge_arcs)[e]);
                    ASSERT_TRUE(*again.check_arcs == *bindings[c].check_arcs);
                    const auto swapped = sta::graph::rebound_leaves(bound[c], again, *changes);
                    for (Index i = 0; swapped && i < std::min<std::size_t>({changes->instances, again.cells.size(), bound[c].cells.size()}); ++i)
                        ASSERT_EQ(std::ranges::find(*swapped, i) != swapped->end(), again.cells[i] != bound[c].cells[i]);
                }
            }
            else
            {
                earlier = *now;
                since = {};
            }
            graph = *now;
            bound = std::move(bindings);
        }
        std::mt19937 random_{1};

        explicit Followed(const std::string &name = "edited", const std::string &text = edited_text)
            : Fixture(name, text, {sta::test::sized_library("big", "X4", 0.6)})
        {
            {
                le::ext::WriteView view = session.write("setup");
                // (Undoing a swap that makes its cell's design as well would link again.)
                EXPECT_TRUE(view.create_design({.library = view.root().get_design(top)->library, .name = "BUF_X4"}));
                EXPECT_TRUE(view.create_net({.schematic = schematic, .name = "VDD"}));
                connect(view, "g3", "VDD", "VDD");
            }
            check();
        }
        // Whether the netlist followed the last edit.
        bool check()
        {
            le::ext::ReadView view = session.read();
            sta::Engine fresh(ctx.other("liberty").value());
            const auto now = engine->netlist(view), linked = fresh.netlist(view);
            EXPECT_EQ(now.has_value(), linked.has_value());
            if (!now || !linked)
            {
                last = nullptr;
                return false;
            }
            const auto cells = engine->leaf_cells(view), others = fresh.leaf_cells(view);
            same_netlist(**now, **linked);
            same_connectivity(view, **now, top);
            const sta::test::NetlistNumbers to(**now);
            EXPECT_EQ((*cells)->leaves.size(), (*now)->instances().size());
            for (Index i = 0; i < (*cells)->leaves.size(); ++i)
                if (to.instances[i] == to.instances.none)
                    EXPECT_EQ((*cells)->leaves[i].cell, nullptr);
                else
                    EXPECT_TRUE((*cells)->leaves[i].cell == (*others)->leaves[to.instances[i]].cell && (*cells)->leaves[i].design == (*others)->leaves[to.instances[i]].design);
            const bool followed = last && last->same_link(**now);
            last = *now;
            check_graph(view, fresh, *cells);
            return followed;
        }
        bool edit(const std::function<void(le::ext::WriteView &)> &change)
        {
            {
                le::ext::WriteView view = session.write("edit");
                change(view);
            }
            return check();
        }
        bool undo()
        {
            EXPECT_TRUE(session.write().undo());
            return check();
        }
        bool redo()
        {
            EXPECT_TRUE(session.write().redo());
            return check();
        }
    };
}

// The netlist follows pins that connect elsewhere and what is added to the top,
// and is what a new link gives.
TEST(Netlist, FollowsEdits)
{
    Followed f;
    const auto old = f.last;
    const auto inner = [&](le::ext::WriteView &view)
    {
        const le::Root &root = view.root();
        return root.get_design_schematic(root.get_design_by_name(root.get_design(f.top)->library, "inner"));
    };
    // Reconnected: a load, a driver, to nothing, and in a block used twice.
    EXPECT_TRUE(f.edit([&](auto &view) { f.connect(view, "g1", "A", "p"); }));
    EXPECT_FALSE(f.engine->messages().count("STA-LNK-004"));
    EXPECT_TRUE(f.edit([&](auto &view) { f.connect(view, "g1", "B", ""); }));
    EXPECT_EQ(f.engine->messages().count("STA-LNK-004")->count, 1u);
    EXPECT_TRUE(f.edit([&](auto &view) { f.connect(view, "g1", "B", "n"); }));
    EXPECT_TRUE(f.edit([&](auto &view) { f.connect(view, "g1", "Z", "r"); }));
    EXPECT_EQ(f.engine->messages().count("STA-LNK-005")->count, 1u);
    EXPECT_EQ(f.engine->messages().count("STA-LNK-006")->count, 1u);
    EXPECT_TRUE(f.undo());
    EXPECT_TRUE(f.edit([&](auto &view) { f.connect(view, "v", "A", "i", inner(view)); }));
    EXPECT_TRUE(f.undo());
    // What was given out stays.
    EXPECT_EQ(old->nets()[old->pins()[old->find_pin("g1/A")].net].name, "n");
    // Buffers, one on the other, then taken out and put back.
    EXPECT_TRUE(f.edit([&](auto &view) { f.buffer(view, "b1", "q", {{"g2", "A"}}); }));
    EXPECT_TRUE(f.edit([&](auto &view) { f.buffer(view, "b0", "b1_z", {{"g2", "A"}}, "BUF_X1"); }));
    EXPECT_NE(f.last->find_instance("b0"), none);
    EXPECT_TRUE(f.edit([&](auto &view) { f.swap(view, "b1", "BUF_X4"); }));
    EXPECT_TRUE(f.edit([&](auto &view) { f.connect(view, "b1", "A", "b0_z"); }));
    for (int i = 0; i < 4; ++i)
        EXPECT_TRUE(f.undo()) << i;
    EXPECT_EQ(f.last->find_instance("b1"), none);
    for (int i = 0; i < 4; ++i)
        EXPECT_TRUE(f.redo()) << i;
    // Two undone and others added before anyone looks.
    ASSERT_TRUE(*f.session.write().undo());
    ASSERT_TRUE(*f.session.write().undo());
    ASSERT_TRUE(*f.session.write().undo());
    EXPECT_TRUE(f.edit([&](auto &view) { f.buffer(view, "b2", "r", {{"f1", "D"}}); }));
    // Its supply is connected too, and its pin made later.
    EXPECT_TRUE(f.edit([&](auto &view) { f.add(view, "b3", "INV_X1", {{"A", "q"}, {"VDD", "VDD"}}); }));
    EXPECT_TRUE(f.edit([&](auto &view) { f.connect(view, "b3", "Z", "p"); }));
    EXPECT_TRUE(f.edit([&](auto &view) { ASSERT_TRUE(view.create_net({.schematic = f.schematic, .name = "alone"})); }));
    EXPECT_TRUE(f.undo());
}

// And what is deleted from the top, wherever it is: its number stands for nothing
// until undo brings it back.
TEST(Netlist, FollowsDeletions)
{
    Followed f;
    const auto instance = [&](const le::ext::WriteView &view, const char *name) { return view.root().get_instance_by_name(f.schematic, name); };
    const auto net = [&](const le::ext::WriteView &view, const char *name) { return view.root().get_net_by_name(f.schematic, name); };
    const auto first = f.last;
    const Index g2 = first->find_instance("g2"), r = first->find_net("r");
    // Deleted, undone, done again, and undone; `graph`: whether that follows too.
    const auto both_ways = [&](const char *what, const std::function<void(le::ext::WriteView &)> &change, bool graph = true)
    {
        SCOPED_TRACE(what);
        const int graphs = f.followed_graphs;
        EXPECT_TRUE(f.edit(change));
        const auto stats = f.last->stats();
        EXPECT_LT(stats.instances + stats.nets, first->stats().instances + first->stats().nets);
        EXPECT_TRUE(f.undo());
        EXPECT_EQ(f.last->live_instances(), f.last->instances().size());
        EXPECT_EQ(f.last->live_nets(), f.last->nets().size());
        EXPECT_TRUE(f.redo());
        EXPECT_TRUE(f.undo());
        EXPECT_EQ(f.followed_graphs, graph ? graphs + 4 : graphs);
    };
    both_ways("a gate", [&](auto &v) { ASSERT_TRUE(v.delete_instance(instance(v, "g2"))); });
    both_ways("the last one", [&](auto &v) { ASSERT_TRUE(v.delete_instance(instance(v, "g3"))); });
    both_ways("one with a supply and one before", [&](auto &v) { ASSERT_TRUE(v.delete_instance(instance(v, "g3")) && v.delete_instance(instance(v, "g1"))); });
    both_ways("a net", [&](auto &v) { ASSERT_TRUE(v.delete_net(net(v, "q"))); });
    both_ways("a gate and its net", [&](auto &v) { ASSERT_TRUE(v.delete_instance(instance(v, "g1")) && v.delete_net(net(v, "q"))); });
    both_ways("a register", [&](auto &v) { ASSERT_TRUE(v.delete_instance(instance(v, "f1"))); }, false);
    // Its supply's net is the last one, and numbered anew.
    EXPECT_TRUE(f.edit([&](auto &v) { ASSERT_TRUE(v.delete_instance(instance(v, "g3"))); }));
    EXPECT_TRUE(f.edit([&](auto &v) { ASSERT_TRUE(v.delete_net(net(v, "VDD"))); }));
    EXPECT_TRUE(*f.session.write().undo());
    EXPECT_TRUE(f.undo());
    EXPECT_EQ(f.last->pg_connections().size(), 1u);
    // What was given out stays.
    EXPECT_FALSE(first->instances()[g2].deleted());

    // Made again with its name, which is then another.
    EXPECT_TRUE(f.edit([&](auto &v) { ASSERT_TRUE(v.delete_instance(instance(v, "g2")) && v.delete_net(net(v, "r"))); }));
    EXPECT_EQ(f.last->find_instance("g2"), none);
    EXPECT_EQ(f.last->find_net("r"), none);
    EXPECT_TRUE(f.last->instances()[g2].deleted() && f.last->nets()[r].deleted);
    EXPECT_TRUE(f.edit(
        [&](auto &v)
        {
            ASSERT_TRUE(v.create_net({.schematic = f.schematic, .name = "r"}));
            f.add(v, "g2", "NOR2_X1", {{"A", "q"}, {"B", "b"}, {"Z", "r"}});
            f.connect(v, "f1", "D", "r");
        }));
    EXPECT_GT(f.last->find_instance("g2"), g2);
    EXPECT_GT(f.last->find_net("r"), r);
    // That deleted as well, and all brought back.
    EXPECT_TRUE(f.edit([&](auto &v) { ASSERT_TRUE(v.delete_instance(instance(v, "g2"))); }));
    for (int i = 0; i < 3; ++i)
        EXPECT_TRUE(f.undo()) << i;
    EXPECT_EQ(f.last->find_instance("g2"), g2);
    EXPECT_EQ(f.last->find_net("r"), r);
    EXPECT_EQ(f.last->instances().size(), first->instances().size());

    // Deleted and brought back, or made and deleted, before anyone looks.
    {
        le::ext::WriteView v = f.session.write("unseen");
        ASSERT_TRUE(v.delete_instance(instance(v, "g1")));
    }
    EXPECT_TRUE(f.undo());
    EXPECT_TRUE(f.edit(
        [&](auto &v)
        {
            f.add(v, "b1", "BUF_X1", {{"A", "q"}});
            ASSERT_TRUE(v.delete_instance(instance(v, "b1")) && v.delete_instance(instance(v, "g1")));
        }));
    EXPECT_TRUE(f.undo());
}

// Each edit it doesn't follow links again.
TEST(Netlist, LinksAgainAfterOtherEdits)
{
    using View = le::ext::WriteView;
    Followed f;
    const auto instance = [&](const View &view, const char *name) { return view.root().get_instance_by_name(f.schematic, name); };
    const auto net = [&](const View &view, const char *name) { return view.root().get_net_by_name(f.schematic, name); };
    const auto pin = [&](const View &view, const char *of, const char *name) { return view.root().get_pin_by_name(instance(view, of), name); };
    const std::pair<const char *, std::function<void(View &)>> edits[] = {
        {"a block's pin", [&](View &v) { ASSERT_TRUE(v.update_pin(pin(v, "u2", "i"), {.net = net(v, "b")})); }},
        {"a block deleted", [&](View &v) { ASSERT_TRUE(v.delete_instance(instance(v, "u2"))); }},
        {"a block added", [&](View &v) { f.add(v, "u3", "inner", {{"i", "q"}}); }},
        {"an instance in a block",
         [&](View &v)
         {
             const le::Root &root = v.root();
             const auto library = root.get_design(f.top)->library;
             const auto inner = root.get_design_schematic(root.get_design_by_name(library, "inner"));
             ASSERT_TRUE(v.create_instance({.schematic = inner, .name = "w", .reference_design = root.get_design_by_name(library, "INV_X1")}));
         }},
        {"an earlier net's name", [&](View &v) { ASSERT_TRUE(v.update_net(net(v, "q"), {.name = "q2"})); }},
        {"an instance's name", [&](View &v) { ASSERT_TRUE(v.update_instance(instance(v, "g2"), {.name = "g9"})); }},
        {"a net joined to another", [&](View &v) { ASSERT_TRUE(v.update_net(net(v, "q"), {.joined_to = net(v, "r")})); }},
        {"a supply", [&](View &v) { ASSERT_TRUE(v.update_pin(pin(v, "g3", "VDD"), {.net = net(v, "b")})); }},
        {"a supply's net deleted", [&](View &v) { ASSERT_TRUE(v.delete_net(net(v, "VDD"))); }},
        {"a block's net deleted", [&](View &v) { ASSERT_TRUE(v.delete_net(net(v, "p"))); }},
        {"a port's net deleted", [&](View &v) { ASSERT_TRUE(v.delete_net(net(v, "b"))); }},
        {"a port", [&](View &v) { ASSERT_TRUE(v.create_port({.schematic = f.schematic, .name = "y", .direction = le::SignalDirection::OUTPUT, .net = net(v, "q")})); }},
        {"another function", [&](View &v) { f.swap(v, "g1", "NOR2_X1"); }},
    };
    for (const auto &[what, edit] : edits)
    {
        SCOPED_TRACE(what);
        EXPECT_FALSE(f.edit(edit));
        EXPECT_FALSE(f.undo());
        // And it follows again from there.
        EXPECT_TRUE(f.edit([&](auto &view) { f.connect(view, "g1", "A", "b"); }));
        EXPECT_TRUE(f.undo());
        if (HasFailure())
            return;
    }
}

// Random edits, undone and redone, several at once.
TEST(Netlist, FollowsRandomEdits)
{
    const char *const more = std::getenv("STA_SEEDS");
    int followed = 0, graphs = 0, all = 0;
    for (int seed = 0, seeds = more ? std::atoi(more) : 10; seed < seeds; ++seed)
    {
        SCOPED_TRACE(seed);
        std::mt19937 random(static_cast<unsigned>(seed));
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        Followed f;
        int made = 0;
        for (int step = 0; step < 40; ++step)
        {
            for (std::size_t i = 0, n = 1 + pick(3); i < n; ++i)
            {
                const std::size_t kind = pick(12);
                if (kind >= 8)
                {
                    if (kind == 11 || !*f.session.write().undo())
                        (void)f.session.write().redo();
                    // But not the design's own making.
                    else if (!f.session.read().root().get_net_by_name(f.schematic, "VDD").valid())
                        ASSERT_TRUE(*f.session.write().redo());
                    continue;
                }
                le::ext::WriteView view = f.session.write("random");
                const le::Root &root = view.root();
                const auto &instances = root.get_schematic_instances(f.schematic);
                const auto &nets = root.get_schematic_nets(f.schematic);
                const std::string net = root.get_net(nets[pick(nets.size())])->name;
                const le::InstanceId at = instances[pick(instances.size())];
                const std::string name = root.get_instance(at)->name;
                const auto &pins = root.get_instance_pins(at);
                const std::string pin = pins.empty() ? "" : root.get_pin(pins[pick(pins.size())])->name;
                if (kind < 4 && !pin.empty() && (name[0] != 'u' || pick(8) == 0))
                    f.connect(view, name, pin, pick(8) ? net : "");
                else if (kind < 6 && !pin.empty() && name[0] != 'u')
                    f.buffer(view, std::format("b{}", ++made), net, {{name, pin}});
                else if (kind < 7 && name[0] != 'u')
                {
                    ASSERT_TRUE(view.delete_instance(pick(4) ? instances.back() : at));
                    if (pick(3) == 0 && net.size() > 1)
                        ASSERT_TRUE(view.delete_net(root.get_net_by_name(f.schematic, net)));
                }
                else if (name[0] == 'b')
                    f.swap(view, name, pick(2) ? "BUF_X4" : "BUF_X1");
            }
            followed += f.check();
            ++all;
            if (HasFatalFailure() || HasFailure())
                return;
        }
        graphs += f.followed_graphs;
    }
    EXPECT_GT(followed, all / 2);
    EXPECT_GT(graphs, all / 4);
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
    EXPECT_EQ(pins, (std::vector<std::string>{"x", "y", "u1/u/Z"}));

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

// sta_bind's settings are StaAnalysis fields; the defaults make no object.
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

// Its nets are those of Layout Engine's connectivity, whatever assigns join, blocks pass
// through and ports leave to their names.
TEST(Netlist, NetsAreLayoutEngines)
{
    const char *const more = std::getenv("STA_SEEDS");
    std::size_t merged = 0, by_name = 0;
    for (int seed = 0, seeds = more ? std::atoi(more) : 20; seed < seeds; ++seed)
    {
        SCOPED_TRACE(seed);
        std::mt19937 random(static_cast<unsigned>(seed));
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        // Blocks b0 to b3, each of cells and blocks before it, then the top.
        std::string text;
        const std::string top = std::format("nets{}", seed);
        for (int block = 0; block < 5; ++block)
        {
            // In no order of their names.
            std::vector<std::string> nets{"z", "b", "y", "a", "x", "m", "c", "k"};
            std::ranges::shuffle(nets, random);
            const auto any = [&] { return nets[pick(nets.size())]; };
            text += std::format("module {} (p, q, r, s);\n  input p, q;\n  output r, s;\n  wire {};\n", block == 4 ? top : std::format("b{}", block),
                                std::accumulate(nets.begin() + 1, nets.end(), nets.front(), [](const auto &a, const auto &b) { return a + ", " + b; }));
            nets.insert(nets.end(), {"p", "q", "r", "s"});
            for (std::size_t i = 0, n = 2 + pick(4); i < n; ++i)
                text += std::format("  NAND2_X1 g{} (.A({}), .B({}), .Z({}));\n", i, any(), any(), any());
            for (std::size_t i = 0, n = block ? 1 + pick(3) : 0; i < n; ++i)
                text += std::format("  b{} u{} (.p({}), .q({}), .r({}), .s({}));\n", pick(static_cast<std::size_t>(block)), i, any(), any(), any(), any());
            for (std::size_t i = 0, n = pick(5); i < n; ++i)
                text += std::format("  assign {} = {};\n", any(), any());
            text += "endmodule\n";
        }
        Fixture f(top, text);
        {
            // Some ports are on the net of their name without saying so.
            le::ext::WriteView view = f.session.write("ports");
            const le::Root &root = view.root();
            std::vector<le::PortId> ports;
            for (const char *design : {"b0", "b1", "b2", "b3", top.c_str()})
                for (const le::PortId port : root.get_schematic_ports(root.get_design_schematic(root.get_design_by_name(root.get_design(f.top)->library, design))))
                    if (pick(3) == 0)
                        ports.push_back(port);
            for (const le::PortId port : ports)
                ASSERT_TRUE(view.update_port(port, {.net = le::NetId{}}));
            by_name += ports.size();
        }
        SCOPED_TRACE(text);
        const auto linked = f.link();
        ASSERT_TRUE(linked) << linked.error().text;
        for (const auto &net : (*linked)->nets())
            merged += net.segments.size() > 1;
        same_connectivity(f.session.read(), **linked, f.top);
        if (HasFailure())
            return;
    }
    EXPECT_GT(merged, 0u);
    EXPECT_GT(by_name, 0u);
}

// A port with no net of its own is on the one of its name, through edits of that net.
TEST(Netlist, FollowsPortsOnTheNetOfTheirName)
{
    Followed f;
    const auto port = [&](const char *name) { return f.session.read().root().get_port_by_name(f.schematic, name); };
    const auto connected = [&](const char *name) { return f.last->pins()[f.last->find_port(name)].net != none; };
    const le::PortId x = port("x");
    f.edit([&](auto &view) { ASSERT_TRUE(view.update_port(x, {.net = le::NetId{}})); });
    EXPECT_TRUE(connected("x"));
    f.edit([&](auto &view) { ASSERT_TRUE(view.update_net(view.root().get_net_by_name(f.schematic, "x"), {.name = "other"})); });
    EXPECT_FALSE(connected("x"));
    f.edit([&](auto &view) { ASSERT_TRUE(view.create_net({.schematic = f.schematic, .name = "x"})); });
    EXPECT_TRUE(connected("x"));
    f.edit([&](auto &view) { f.connect(view, "g1", "A", "x"); });
    f.edit([&](auto &view) { ASSERT_TRUE(view.delete_net(view.root().get_net_by_name(f.schematic, "x"))); });
    EXPECT_FALSE(connected("x"));
    f.undo();
    EXPECT_TRUE(connected("x"));
    f.redo();
    EXPECT_FALSE(connected("x"));
}

// A design that Liberty has a cell for is that cell, whatever netlist it has: the nets
// inside it join nothing.
TEST(Netlist, ACellsOwnNetlistIsNotLinked)
{
    Fixture f("celled", "module BUF_X1 (input A, output Z);\n  wire m;\n  INV_X1 a (.A(A), .Z(m));\n  INV_X1 b (.A(m), .Z(Z));\n  assign Z = A;\nendmodule\n"
                        "module block (input i, output o);\n  BUF_X1 u (.A(i), .Z(o));\nendmodule\n"
                        "module celled (input a, output y);\n  wire n;\n  block u1 (.i(a), .o(n));\n  BUF_X1 u2 (.A(n), .Z(y));\nendmodule\n");
    const le::Root &root = f.session.read().root();
    const le::DesignId buffer = root.get_instance(root.get_instance_by_name(f.schematic, "u2"))->reference_design;
    ASSERT_FALSE(root.get_schematic_instances(root.get_design_schematic(buffer)).empty());
    auto linked = f.link();
    ASSERT_TRUE(linked) << linked.error().text;
    const FlatNetlist &n = **linked;
    EXPECT_EQ(instance_names(n, {0, 1}), (std::vector<std::string>{"u1/u", "u2"}));
    EXPECT_EQ(n.stats().instances, 2u);
    EXPECT_EQ(n.stats().hier_instances, 1u);
    EXPECT_EQ(n.nets().size(), 3u);
    EXPECT_NE(n.find_net("a"), n.find_net("n"));
    EXPECT_EQ(n.find_net("u1/o"), n.find_net("n"));
}

// However many database Pins an instance has, the cell's find theirs, and each of the
// others is reported.
TEST(Netlist, FindsItsCellsPinsAmongMany)
{
    for (const int extra : {0, 1, 14, 15, 40})
    {
        SCOPED_TRACE(extra);
        std::string ports, connections;
        for (int i = 0; i < extra; ++i)
        {
            ports += std::format("input p{}, ", i);
            connections += std::format(".p{}(a), ", i);
        }
        Fixture f("wide", "module BUF_X1 (" + ports + "output Z, input A);\nendmodule\n"
                          "module wide (input a, input b, output y);\n  BUF_X1 u (" + connections + ".Z(y), .A(b));\nendmodule\n");
        auto linked = f.link();
        ASSERT_TRUE(linked) << linked.error().text;
        const FlatNetlist &n = **linked;
        ASSERT_EQ(n.instances()[0].pin_count, 2u);
        EXPECT_TRUE(n.pins()[n.find_pin("u/A")].pin.valid());
        EXPECT_EQ(n.pins()[n.find_pin("u/A")].net, n.find_net("b"));
        EXPECT_EQ(n.pins()[n.find_pin("u/Z")].net, n.find_net("y"));
        EXPECT_EQ(f.count("STA-LNK-007"), std::size_t(extra));
        EXPECT_EQ(f.count("STA-LNK-004"), 0u);
    }
}
