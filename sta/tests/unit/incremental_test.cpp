// Incremental updates against full runs: after each of many random edits, undo
// and redo, every number an engine that has been kept gives is, bit for bit,
// what a new engine gives; and a local edit works out its cone only.

#include "moment_library.hpp"
#include "current_library.hpp"
#include "path_listing.hpp"
#include "renumbered.hpp"

#include "model/analysis.hpp"
#include "report/paths.hpp"
#include "results/snapshot.hpp"
#include "si/crosstalk.hpp"
#include "sta/timing.hpp"
#include "util/same_bits.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <thread>

using namespace sta::test;
using sta::netlist::Index;
using sta::util::same_bits;

namespace
{
    constexpr double ff = 1e-15;

    struct Edited : Paths
    {
        le::RcCornerId corner;
        // Whether edit() makes couplings and changes what crosstalk depends on.
        bool crosstalk = false;
        // Whether it changes how cells vary.
        bool statistical = false;
        // Whether it changes depth derates and where cells are.
        bool depths = false;
        // Whether cells have tables by distance for statistical timing, and it changes where cells are.
        bool distances = false;
        // The Schematic of the block used twice, if there is one, for edit() to change.
        le::SchematicId block;
        std::vector<le::PlacementId> placements;

        explicit Edited(const std::string &design, const std::string &text = {}, const std::vector<std::string> &liberty_texts = {}) : Paths(design, text, liberty_texts)
        {
            corner = *session.write("corner").create_rc_corner({.name = "typ"});
        }

        static le::Point anywhere(std::mt19937 &random) { return {static_cast<int>(random() % 100000), static_cast<int>(random() % 100000)}; }

        void option(const char *name, const std::string &value)
        {
            le::ext::WriteView view = session.write("option");
            auto set = sta::model::set_option(view, name, value);
            ASSERT_TRUE(set) << set.error().text;
        }

        // RC on a net: from its driver two resistors in a row to each other pin (0
        // ohms: one lumped capacitance), with `farads` along them, so that no
        // load's response is one pole. `coupling` goes from its last node to
        // `neighbour`'s first one, or to nets that aren't known when that has no RC.
        void wire(const std::string &name, double ohms, double farads, double coupling = 0, const std::string &neighbour = {})
        {
            le::ext::WriteView view = session.write("extract");
            wire(view, name, ohms, farads, coupling, neighbour);
        }
        void wire(le::ext::WriteView &view, const std::string &name, double ohms, double farads, double coupling = 0, const std::string &neighbour = {})
        {
            const Index net = netlist->find_net(name);
            ASSERT_NE(net, sta::netlist::none) << name;
            le::ext::ParasiticsBuilder rc;
            const auto add = [&](std::uint32_t node, Index pin)
            {
                if (netlist->pins()[pin].is_port())
                    rc.add_port(node, le::OccurrenceOf<le::PortId>{netlist->pins()[pin].port, {}});
                else
                    rc.add_pin(node, netlist->pin_occurrence(pin));
            };
            std::vector<Index> pins(netlist->nets()[net].pins.begin(), netlist->nets()[net].pins.end());
            if (pins.empty())
                return;
            std::ranges::stable_partition(pins, [&](Index p) { return netlist->pins()[p].drives(); });
            const std::uint32_t root = rc.add_node();
            rc.add_capacitor(root, farads / static_cast<double>(pins.size()));
            std::uint32_t last = root;
            for (std::size_t i = 0; i < pins.size(); ++i)
            {
                const std::uint32_t node = i == 0 || ohms == 0 ? root : rc.add_node();
                add(node, pins[i]);
                if (node == root)
                    continue;
                last = node;
                const std::uint32_t middle = rc.add_node();
                rc.add_resistor(root, middle, ohms * static_cast<double>(i) / 2);
                rc.add_resistor(middle, node, ohms * static_cast<double>(i) / 2);
                rc.add_capacitor(middle, farads / static_cast<double>(pins.size()));
                rc.add_capacitor(node, farads / static_cast<double>(pins.size()));
            }
            if (coupling > 0)
            {
                le::NetParasiticsId other;
                if (const Index near = netlist->find_net(neighbour); near != sta::netlist::none && near != net)
                    for (const le::NetParasiticsId id : view.root().get_rc_corner_net_parasitics(corner))
                        if (view.root().get_net_parasitics(id)->net == netlist->net_occurrence(near))
                            other = id;
                rc.add_coupling(last, other, 0, coupling);
            }
            const auto made = rc.create(view, corner, netlist->net_occurrence(net), "mock");
            ASSERT_TRUE(made) << made.error();
        }

        // After an edit to the connections, for wire() and loads().
        void relink()
        {
            const auto linked = link();
            ASSERT_TRUE(linked) << linked.error().text;
            netlist = *linked;
        }

        // Deletes cells of the top, what they drive then being driven by what was on
        // their pin A, or by nothing; and maybe the nets they drove.
        void take_out(le::ext::WriteView &view, const std::vector<std::pair<std::string, std::string>> &cells, bool join = false, bool nets = false)
        {
            const le::Root &root = view.root();
            for (const auto &[name, output] : cells)
            {
                const le::InstanceId at = root.get_instance_by_name(schematic, name);
                const le::NetId from = root.get_pin(root.get_pin_by_name(at, "A"))->net, to = root.get_net_by_name(schematic, output);
                ASSERT_TRUE(view.delete_instance(at));
                if (join)
                {
                    const auto &on = root.get_net_pins(to);
                    for (const le::PinId pin : std::vector(on.begin(), on.end()))
                        ASSERT_TRUE(view.update_pin(pin, {.net = from}));
                }
                if (nets)
                    ASSERT_TRUE(view.delete_net(to));
            }
        }

        // Whether a net of the top has RC.
        bool wired(const std::string &name)
        {
            const Index net = netlist->find_net(name);
            const le::ext::ReadView view = session.read();
            return net != sta::netlist::none && std::ranges::any_of(view.root().get_rc_corner_net_parasitics(corner), [&](le::NetParasiticsId id)
                                                                    { return view.root().get_net_parasitics(id)->net == netlist->net_occurrence(net); });
        }
        // Every net's pins, by name.
        std::map<std::string, std::vector<std::string>> connections() const
        {
            std::map<std::string, std::vector<std::string>> out;
            for (const auto &net : netlist->nets())
                for (const Index p : net.pins)
                    out[net.name].push_back(netlist->pin_name(p));
            return out;
        }

        // The pins of the top's own cells a net leads to: instance and pin name.
        std::vector<std::pair<std::string, std::string>> loads(const std::string &name)
        {
            std::vector<std::pair<std::string, std::string>> out;
            const Index net = netlist->find_net(name);
            if (net == sta::netlist::none)
                return out;
            for (const Index p : netlist->nets()[net].pins)
                if (!netlist->pins()[p].is_port() && !netlist->pins()[p].drives() && netlist->instances()[netlist->pins()[p].instance].hier_parent == 0)
                {
                    const std::string pin = netlist->pin_name(p);
                    out.emplace_back(pin.substr(0, pin.rfind('/')), pin.substr(pin.rfind('/') + 1));
                }
            return out;
        }

        sta::Engine::Worked worked() { return engine->worked(scenario); }

        // The kept engine's timing is a new engine's, whether that gives a result
        // or refuses.
        void same_as_new(bool slack = true)
        {
            le::ext::ReadView view = session.read();
            sta::Engine fresh(ctx.other("liberty").value());
            if (!slack)
            {
                const auto a = engine->delay_calc(view, scenario), b = fresh.delay_calc(view, scenario);
                ASSERT_EQ(a.has_value(), b.has_value());
                if (a)
                    same(**a, **b);
                return;
            }
            // What the kept engine says each time it brings the timing up to date is
            // what a full run says.
            const char *const said[] = {"STA-DLY-002", "STA-DLY-001", "STA-DLY-007", "STA-SRC-016", "STA-SRC-022", "STA-SRC-024", "STA-SRC-028", "STA-SRC-029", "STA-DLY-009",
                                        "STA-VAR-002", "STA-VAR-003", "STA-VAR-006", "STA-DLY-010"};
            std::vector<std::uint64_t> before;
            for (const char *id : said)
                before.push_back(reported(id));
            const auto a = engine->slacks(view, scenario), b = fresh.slacks(view, scenario);
            ASSERT_EQ(a.has_value(), b.has_value()) << (a ? b.error().text : a.error().text);
            // (Some nets never have RC: said whenever the delays are.)
            if (reported(said[0]) != before[0])
                for (std::size_t i = 0; i < before.size(); ++i)
                {
                    const auto count = fresh.messages().count(said[i]);
                    ASSERT_EQ(reported(said[i]) - before[i], count ? count->count : 0) << said[i];
                }
            if (!a)
            {
                ASSERT_EQ(a.error().text, b.error().text);
                return;
            }
            same((*a)->arrivals().clocks().network(), (*b)->arrivals().clocks().network());
            const Derates &x = (*a)->arrivals().clocks().derates(), &y = (*b)->arrivals().clocks().derates();
            ASSERT_EQ(x.by_depth(), y.by_depth());
            ASSERT_EQ(x.by_distance(), y.by_distance());
            if (x.by_extents())
            {
                const sta::test::NetlistNumbers numbers((*a)->arrivals().graph().netlist());
                for (const Index i : numbers.instances.live())
                    for (const PathUse use : {PathUse::clock, PathUse::data})
                        ASSERT_TRUE(x.extent(i, use) == y.extent(numbers.instances[i], use)) << i;
            }
            if (!testing::Test::HasFatalFailure())
                same(**a, **b);
        }

        static void same(const DelayCalc &a, const DelayCalc &b)
        {
            const auto &graph = a.graph();
            const sta::test::GraphNumbers numbers(graph);
            ASSERT_EQ(numbers.vertices.count(), b.graph().vertices().size());
            ASSERT_EQ(numbers.edges.count(), b.graph().edges().size());
            ASSERT_EQ(numbers.nets.count(), b.graph().netlist().nets().size());
            for (const EdgeId e : numbers.edges.live())
            {
                const EdgeId to = numbers.edges[e];
                ASSERT_TRUE(same_bits(a.edge(e).delay, b.edge(to).delay) && same_bits(a.edge(e).slew, b.edge(to).slew)) << e;
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        ASSERT_EQ(a.added(e, mm, rf), b.added(to, mm, rf)) << e;
                ASSERT_TRUE(same_bits(a.edge(e).beyond, b.edge(to).beyond) && a.edge(e).unsettled == b.edge(to).unsettled) << e;
                for (int mm : {early, late})
                    for (int i : {rise, fall})
                        for (int o : {rise, fall})
                            ASSERT_TRUE(same_bits(a.sigma(e, mm, i, o), b.sigma(to, mm, i, o)) && same_bits(a.third(e, mm, i, o), b.third(to, mm, i, o))) << e;
            }
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                {
                    for (const VertexId v : numbers.vertices.live())
                    {
                        const VertexId to = numbers.vertices[v];
                        ASSERT_TRUE(same_bits(a.slew(v, mm, rf), b.slew(to, mm, rf))) << v;
                        if (!graph.vertices()[v].drives)
                            continue;
                        ASSERT_TRUE(a.driver_load(v, mm, rf) == b.driver_load(to, mm, rf)) << v;
                        const auto *i = a.wave(v, mm, rf), *j = b.wave(to, mm, rf);
                        ASSERT_TRUE((i == nullptr) == (j == nullptr) && (!i || *i == *j)) << v;
                    }
                    for (const EdgeId e : numbers.edges.live())
                    {
                        const WireMoments *x = a.wire(e, mm, rf), *y = b.wire(numbers.edges[e], mm, rf);
                        ASSERT_EQ(x == nullptr, y == nullptr) << e;
                        if (!x)
                            continue;
                        ASSERT_TRUE(x->m1 == y->m1 && x->m2 == y->m2 && x->m3 == y->m3) << e;
                    }
                    for (const Index net : numbers.nets.live())
                    {
                        const Index to = numbers.nets[net];
                        ASSERT_TRUE(a.net_capacitance(net, mm, rf) == b.net_capacitance(to, mm, rf) && a.wire_capacitance(net, mm, rf) == b.wire_capacitance(to, mm, rf) &&
                                    a.has_rc(net, mm) == b.has_rc(to, mm) && a.ideal(net) == b.ideal(to) && a.fanout(net) == b.fanout(to))
                            << net;
                    }
                    for (const Index port : graph.netlist().ports())
                        for (const bool clock_fall : {false, true})
                            ASSERT_TRUE(same_bits(a.drive_delay(port, "clk", clock_fall, mm, rf), b.drive_delay(port, "clk", clock_fall, mm, rf)) &&
                                        same_bits(a.drive_variation(port, "clk", clock_fall, mm, rf).sigma, b.drive_variation(port, "clk", clock_fall, mm, rf).sigma) &&
                                            same_bits(a.drive_variation(port, "clk", clock_fall, mm, rf).third, b.drive_variation(port, "clk", clock_fall, mm, rf).third));
                }
            ASSERT_EQ(a.stats().edges, b.stats().edges);
            ASSERT_EQ(a.stats().nets, b.stats().nets);
            ASSERT_EQ(a.stats().nets_without_rc, b.stats().nets_without_rc);
            ASSERT_EQ(a.stats().extrapolated_edges, b.stats().extrapolated_edges);
            ASSERT_EQ(a.stats().unsettled_edges, b.stats().unsettled_edges);
            ASSERT_EQ(a.stats().varied_edges, b.stats().varied_edges);
            ASSERT_EQ(a.stats().unvaried_edges, b.stats().unvaried_edges);
            ASSERT_EQ(a.stats().current_edges, b.stats().current_edges);
            ASSERT_EQ(a.stats().table_edges, b.stats().table_edges);
        }

        static void same(const ClockNetwork &a, const ClockNetwork &b)
        {
            ASSERT_EQ(a.clocks().size(), b.clocks().size());
            const sta::test::GraphNumbers numbers(a.graph());
            const auto &vertices = numbers.vertices;
            ASSERT_TRUE(a.ranks() == b.ranks());
            ASSERT_TRUE(std::ranges::equal(a.gates(), b.gates(),
                                           [&](ClockGate x, const ClockGate &y)
                                           {
                                               x.instance = numbers.instances[x.instance];
                                               x.clock_pin = vertices[x.clock_pin];
                                               x.enable_pin = vertices[x.enable_pin];
                                               x.output = vertices[x.output];
                                               return x == y;
                                           }));
            const auto cases = [](const auto &x, const auto &y) { return std::ranges::equal(x, y, [](const auto &m, const auto &n) { return std::ranges::equal(m, n, [](double i, double j) { return same_bits(i, j); }); }); };
            for (std::size_t c = 0; c < a.clocks().size(); ++c)
            {
                const auto &x = a.clocks()[c], &y = b.clocks()[c];
                ASSERT_TRUE(x.name == y.name && x.id == y.id && x.valid == y.valid && x.period == y.period && x.waveform == y.waveform && x.generated == y.generated &&
                            x.combinational == y.combinational && x.shifted == y.shifted && x.propagated == y.propagated)
                    << x.name;
                ASSERT_TRUE(x.master == y.master && vertices[x.master_vertex] == y.master_vertex && vertices.all(x.sources) == y.sources) << x.name;
                ASSERT_TRUE(std::ranges::equal(x.paths, y.paths,
                                               [&](SourcePath m, const SourcePath &n)
                                               {
                                                   m.vertices = vertices.all(m.vertices);
                                                   return m == n;
                                               }))
                    << x.name;
                ASSERT_TRUE(std::ranges::equal(x.source_latency, y.source_latency, cases) && std::ranges::equal(x.source_dynamic, y.source_dynamic, cases) &&
                            cases(x.network_latency, y.network_latency) && cases(x.transition, y.transition))
                    << x.name;
                ASSERT_TRUE(std::ranges::equal(a.points(static_cast<int>(c)), b.points(static_cast<int>(c)),
                                               [&](ClockPoint m, const ClockPoint &n)
                                               {
                                                   m.vertex = vertices[m.vertex];
                                                   return m == n;
                                               }))
                    << x.name;
            }
            for (const VertexId v : vertices.live())
                ASSERT_TRUE(std::ranges::equal(a.at(v), b.at(vertices[v])) && a.is_clock_source(v) == b.is_clock_source(vertices[v])) << v;
        }

        static void same(const Slacks &a, const Slacks &b)
        {
            const Arrivals &x = a.arrivals(), &y = b.arrivals();
            same(*x.clocks().delays_ptr(), *y.clocks().delays_ptr());
            if (testing::Test::HasFatalFailure())
                return;
            const auto &network = x.clocks().network();
            ASSERT_EQ(network.clocks().size(), y.clocks().network().clocks().size());
            for (int c = 0; c < static_cast<int>(network.clocks().size()); ++c)
            {
                ASSERT_EQ(network.points(c).size(), y.clocks().network().points(c).size());
                for (int p = 0; p < static_cast<int>(network.points(c).size()); ++p)
                    for (int mm : {early, late})
                        for (int edge : {rise, fall})
                            for (int rf : {rise, fall})
                                ASSERT_TRUE(same_bits(x.clocks().arrival(c, p, mm, edge, rf), y.clocks().arrival(c, p, mm, edge, rf)) &&
                                            same_bits(x.clocks().spread(c, p, mm, edge, rf), y.clocks().spread(c, p, mm, edge, rf)));
            }
            ASSERT_EQ(x.reached(), y.reached());
            const sta::test::GraphNumbers numbers(x.graph());
            const auto &vertices = numbers.vertices;
            for (VertexId v = 0; v < x.graph().vertices().size(); ++v)
            {
                const VertexId to = vertices[v];
                const auto here = x.at(v), there = to == vertices.none ? std::span<const Arrival>{} : y.at(to);
                ASSERT_EQ(here.size(), there.size());
                for (std::size_t i = 0; i < here.size(); ++i)
                {
                    // The states' numbers may differ, but not their order.
                    const Tag s = Arrivals::tag(here[i].tag), t = Arrivals::tag(there[i].tag);
                    ASSERT_TRUE(s.clock == t.clock && s.edge == t.edge && s.clock_as_data == t.clock_as_data && s.no_latency == t.no_latency);
                    ASSERT_TRUE(x.state(here[i].tag) == y.state(there[i].tag));
                    ASSERT_TRUE(same_bits(here[i].v, there[i].v)) << x.graph().netlist().pin_name(x.graph().vertices()[v].pin);
                    for (int mm : {early, late})
                        for (int rf : {rise, fall})
                            ASSERT_TRUE(same_bits(a.required(v, i, mm, rf), b.required(to, i, mm, rf)) && same_bits(x.spread(here[i], mm, rf), y.spread(there[i], mm, rf))) << x.graph().netlist().pin_name(x.graph().vertices()[v].pin);
                }
            }
            for (const VertexId v : vertices.live())
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        ASSERT_TRUE(same_bits(a.slack(v, mm, rf), b.slack(vertices[v], mm, rf))) << x.graph().netlist().pin_name(x.graph().vertices()[v].pin);
            ASSERT_EQ(a.endpoints().size(), b.endpoints().size());
            for (std::size_t i = 0; i < a.endpoints().size(); ++i)
            {
                const EndpointSlack &e = a.endpoints()[i], &f = b.endpoints()[i];
                ASSERT_TRUE(vertices[e.endpoint] == f.endpoint && e.mm == f.mm && e.group == f.group);
                ASSERT_TRUE(same_bits(e.slack, f.slack)) << e.slack << " " << f.slack;
            }
            for (int mm : {early, late})
            {
                ASSERT_EQ(a.summary(mm).worst, b.summary(mm).worst);
                ASSERT_EQ(a.summary(mm).total_negative, b.summary(mm).total_negative);
            }
            for (const EndpointSlack &e : a.endpoints())
            {
                std::vector<double> checks[2];
                for (int k : {0, 1})
                    (k ? b : a).for_each_check(k ? vertices[e.endpoint] : e.endpoint, [&](const Check &c) { checks[k].insert(checks[k].end(), {c.arrival, c.required, c.slack(), c.opens, c.borrowed(), c.variance(), c.spread().third}); });
                ASSERT_TRUE(std::ranges::equal(checks[0], checks[1], [](double m, double n) { return same_bits(m, n); }));
            }
            const auto p = find_paths(a, {.max_paths = 20, .nworst = 3}), q = find_paths(b, {.max_paths = 20, .nworst = 3});
            ASSERT_EQ(p.size(), q.size());
            for (std::size_t i = 0; i < p.size(); ++i)
                ASSERT_TRUE(vertices[p[i].check.endpoint] == q[i].check.endpoint && same_bits(p[i].slack(), q[i].slack()) && p[i].borrowed == q[i].borrowed);
        }
    };

    // Another two sizes of the synthetic library's cells: a stronger one, and one
    // whose library measures slews between other thresholds.
    // With `currents` the first one and the usual ones have output currents and receivers' capacitances,
    // NAND2's by what it drives, and there is a third size that differs from the usual one in those only.
    std::vector<std::string> sizes(bool currents = false)
    {
        const std::string strong = sized_library("strong", "X4", 0.6), other = sized_library("other", "X3", 1.3, 30);
        if (!currents)
            return {strong, other};
        const CurrentLibrary has{.curved = true, .receivers = true, .arcs_of = "NAND2"};
        CurrentLibrary changed = has;
        changed.before = 1.3;
        return {with_currents(standard_library(), has), with_currents(strong, has), other, with_currents(sized_library("same", "X7", 1), changed)};
    }

    // The usual sizes with moments, but for the one measured another way.
    std::vector<std::string> varied_sizes()
    {
        const std::vector<std::string> plain = sizes();
        return {with_moments(standard_library(), 0.15), with_moments(plain[0], 0.1), plain[1]};
    }

    // The usual sizes with tables by distance: two different ones, and one size without.
    std::vector<std::string> distant_sizes()
    {
        const auto with_table = [](std::string text, const char *late, const char *early)
        {
            const std::size_t at = text.find("{\n") + 2;
            return text.insert(at, std::format("  default_ocv_derate_distance_group : far;\n  ocv_table_template (by_distance) {{\n    variable_1 : path_distance;\n    index_1 (\"0, 40, 150\");\n  }}\n"
                                               "  ocv_derate (far) {{\n    ocv_derate_factors (by_distance) {{\n      rf_type : rise_and_fall;\n      derate_type : late;\n      path_type : clock_and_data;\n      values (\"{}\");\n    }}\n"
                                               "    ocv_derate_factors (by_distance) {{\n      rf_type : fall;\n      derate_type : early;\n      path_type : data;\n      values (\"{}\");\n    }}\n  }}\n",
                                               late, early));
        };
        const std::vector<std::string> plain = sizes();
        return {with_table(standard_library(), "1, 1.1, 1.4", "1, 0.95, 0.8"), with_table(plain[0], "1.02, 1.2, 1.3", "0.98, 0.9, 0.85"), plain[1]};
    }

    // Random logic between flops (and latches), with a buffered clock tree, a
    // divided clock and ports; and maybe a block used twice in it.
    std::string random_design(const std::string &name, std::mt19937 &random, int gates, int flops, bool latches, bool blocks = false)
    {
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        std::string body = "  wire k0;\n  CKBUF_X1 c0 (.A(clk), .Z(k0));\n";
        for (int i = 0; i < flops; ++i)
            body += std::format("  wire q{0};\n", i);
        std::vector<std::string> clocks{"k0"}, nets{"d0", "d1", "d2"};
        for (int i = 1; i < 6; ++i)
        {
            // Some of them gate the clock.
            const std::string &from = clocks[pick(clocks.size())];
            const std::string enable = pick(4) ? std::format("q{}", pick(static_cast<std::size_t>(flops))) : std::format("d{}", pick(3));
            const char *cell = std::vector{"CKBUF_X1", "CKBUF_X1", "NAND2_X1", "NOR2_X1"}[pick(4)];
            body += std::format("  wire k{0};\n  {1} c{0} (.A({2}), {3}.Z(k{0}));\n", i, cell, from, cell[0] == 'N' ? ".B(" + enable + "), " : "");
            clocks.push_back(std::format("k{}", i));
        }
        body += "  wire div, divn;\n  DFF_X1 rd (.D(divn), .CK(k0), .Q(div));\n  INV_X1 cd (.A(div), .Z(divn));\n";
        for (int i = 0; i < flops; ++i)
            nets.push_back(std::format("q{}", i));
        std::string block;
        if (blocks)
        {
            block = std::format("module {}_block (ck, a, b, x, y);\n  input ck, a, b;\n  output x, y;\n  wire m0, m1, m2, m3, m4, h;\n"
                                "  NAND2_X1 g0 (.A(a), .B(b), .Z(m0));\n  XOR2_X1 g1 (.A(m0), .B(h), .Z(m1));\n  CKBUF_X1 c0 (.A(ck), .Z(m4));\n"
                                "  DFF_X1 r0 (.D(m1), .CK(m4), .Q(h));\n  NOR2_X1 g2 (.A(h), .B(b), .Z(m2));\n  BUF_X1 g3 (.A(m2), .Z(y));\n"
                                "  DFF_X1 r1 (.D(m2), .CK(m4), .Q(m3));\n  INV_X1 g4 (.A(m3), .Z(x));\nendmodule\n",
                                name);
            for (int i : {0, 1})
            {
                body += std::format("  wire p{0}, p{1};\n  {2}_block u{3} (.ck({4}), .a(d{3}), .b(q{5}), .x(p{0}), .y(p{1}));\n", 2 * i, 2 * i + 1, name, i,
                                    clocks[pick(clocks.size())], pick(static_cast<std::size_t>(flops)));
                nets.push_back(std::format("p{}", 2 * i));
                nets.push_back(std::format("p{}", 2 * i + 1));
            }
        }
        for (int i = 0; i < gates; ++i)
        {
            const auto net = [&] { return nets[nets.size() - 1 - pick(std::min<std::size_t>(nets.size(), 14))]; };
            const char *cell = std::vector{"NAND2_X1", "NOR2_X1", "XOR2_X1", "BUF_X1", "INV_X1"}[pick(5)];
            body += std::format("  wire n{};\n", i);
            if (cell[3] == '_' && std::string_view(cell) != "NOR2_X1")
                body += std::format("  {} g{} (.A({}), .Z(n{}));\n", cell, i, net(), i);
            else
                body += std::format("  {} g{} (.A({}), .B({}), .Z(n{}));\n", cell, i, net(), net(), i);
            nets.push_back(std::format("n{}", i));
        }
        for (int i = 0; i < flops; ++i)
        {
            const std::string data = std::format("n{}", gates - 1 - static_cast<int>(pick(static_cast<std::size_t>(gates) / 2)));
            const std::string clock = pick(5) == 0 ? "div" : clocks[pick(clocks.size())];
            body += latches && pick(3) == 0 ? std::format("  LATCH_X1 r{} (.D({}), .G({}), .Q(q{}));\n", i, data, clock, i)
                                            : std::format("  DFF_X1 r{} (.D({}), .CK({}), .Q(q{}));\n", i, data, clock, i);
        }
        return block + std::format("module {} (clk, d0, d1, d2, y0, y1);\n  input clk, d0, d1, d2;\n  output y0, y1;\n{}  BUF_X1 o0 (.A(n{}), .Z(y0));\n  BUF_X1 o1 (.A(n{}), "
                           ".Z(y1));\nendmodule\n",
                           name, body, gates - 1, gates - 2);
    }

    void constrain(Edited &f)
    {
        f.sdc({"create_clock -name clk -period 0.6 [get_ports clk]", "create_generated_clock -name half -source [get_ports clk] -divide_by 2 [get_pins rd/Q]",
               "set_propagated_clock [all_clocks]", "set_input_delay 0.1 -clock clk [get_ports {d0 d1 d2}]", "set_output_delay 0.1 -clock clk [get_ports {y0 y1}]",
               "set_input_transition 0.05 [get_ports {d0 d1 d2 clk}]", "set_timing_derate -late 1.05", "set_timing_derate -early 0.95"});
    }

    // An overridden delay, transition or check made at random, or an earlier one
    // changed or taken away. What isn't there to be overridden is refused.
    void override_one(Edited &f, std::mt19937 &random, const std::string &gate, const std::string &flop, const std::string &net)
    {
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        const double value = 0.01 * ns * static_cast<double>(1 + pick(20));
        const auto rf = std::vector{le::StaRiseFall::BOTH, le::StaRiseFall::RISE, le::StaRiseFall::FALL}[pick(3)];
        const auto mm = std::vector{le::StaMinMax::BOTH, le::StaMinMax::MIN, le::StaMinMax::MAX}[pick(3)];
        const bool add = pick(2);
        const auto place = [&](Index p) { return f.netlist->pins()[p].is_port() ? le::OccurrenceOf<le::PinId>{} : f.netlist->pin_occurrence(p); };
        const auto pin = [&](const std::string &name)
        {
            const Index p = f.netlist->find_pin(name);
            return p == sta::netlist::none ? le::OccurrenceOf<le::PinId>{} : place(p);
        };
        le::ext::WriteView view = f.session.write("override");
        const le::Root &root = view.root();
        switch (pick(7))
        {
        case 0:
        case 1:
            (void)view.create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::CELL, .from = pin(gate + (pick(2) ? "/A" : "/B")), .to = pin(gate + "/Z"),
                                                   .rf = rf, .min_max = mm, .add = add, .value = value});
            break;
        case 2:
            if (const Index n = f.netlist->find_net(net); n != sta::netlist::none && f.netlist->nets()[n].pins.size() > 1)
            {
                std::vector<Index> pins(f.netlist->nets()[n].pins.begin(), f.netlist->nets()[n].pins.end());
                std::ranges::stable_partition(pins, [&](Index p) { return f.netlist->pins()[p].drives(); });
                const Index to = pins[1 + pick(pins.size() - 1)];
                (void)view.create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::NET, .from = place(pins[0]), .from_port = f.netlist->pins()[pins[0]].port,
                                                       .to = place(to), .to_port = f.netlist->pins()[to].port, .rf = rf, .min_max = mm, .add = add, .value = value});
            }
            break;
        case 3:
            (void)view.create_sta_transition_override({.scenario = f.scenario, .pin = pin(gate + (pick(2) ? "/A" : "/Z")), .rf = rf, .min_max = mm, .value = value});
            break;
        case 4:
            (void)view.create_sta_check_override({.scenario = f.scenario, .check = pick(2) ? le::StaLibraryCheck::SETUP : le::StaLibraryCheck::HOLD, .from = pin(flop + "/CK"),
                                                   .to = pin(flop + "/D"), .rf = rf, .add = add, .value = value});
            break;
        case 5:
            if (const auto &all = root.get_sta_scenario_delay_overrides(f.scenario); !all.empty())
                ASSERT_TRUE(view.update_sta_delay_override(all[pick(all.size())], {.rf = rf, .add = add, .value = value}));
            break;
        default:
            if (const auto &all = root.get_sta_scenario_delay_overrides(f.scenario); !all.empty())
                ASSERT_TRUE(view.delete_sta_delay_override(all[pick(all.size())]));
        }
    }

    // One random edit; the same seed gives the same ones.
    // A depth derate made, changed or deleted, or what goes with them.
    void edit_depths(Edited &f, std::mt19937 &random)
    {
        const auto pick = [&](std::size_t n) { return random() % n; };
        const auto random_table = [&]
        {
            const bool is_early = pick(2);
            le::StaDepthDerateData d{.early_late = is_early ? le::StaEarlyLate::EARLY : le::StaEarlyLate::LATE};
            if (pick(4) == 0)
                d.kind = le::StaArcKind::NET;
            else if (pick(3) == 0)
                d.cells = {std::vector{"NAND2*", "DFF*", "CKBUF*", "sta_tt_0p9v/XOR2_X1"}[pick(4)]};
            d.rf = std::vector{le::StaRiseFall::BOTH, le::StaRiseFall::RISE, le::StaRiseFall::FALL}[pick(3)];
            d.part = std::vector{le::StaPathPart::BOTH, le::StaPathPart::CLOCK, le::StaPathPart::DATA}[pick(3)];
            if (pick(4))
                d.depths = {1, 3, 6};
            if (d.depths.empty() || pick(3))
                d.distances = {0, 40, 150};
            for (std::size_t i = 0, n = std::max<std::size_t>(d.depths.size(), 1) * std::max<std::size_t>(d.distances.size(), 1); i < n; ++i)
                d.values.push_back(is_early ? 0.6 + 0.01 * static_cast<double>(pick(40)) : 1 + 0.01 * static_cast<double>(pick(40)));
            return d;
        };
        const std::string gate = std::format("g{}", pick(60));
        switch (pick(9))
        {
        case 0:
            f.option("aocv_enabled", pick(4) ? "1" : "0");
            return;
        case 1:
            f.option("aocv_default_distance", pick(2) ? "0" : "70");
            return;
        case 2:
            (void)f.run(std::format("set_timing_derate -late -aocvm_guardband {} [get_cells {}]", 1 + 0.01 * static_cast<double>(pick(9)), gate));
            return;
        case 3:
            (void)f.run(std::format("set_timing_derate -early -increment -0.0{} [get_cells {}]", pick(9), gate));
            return;
        default:
            break;
        }
        le::ext::WriteView view = f.session.write("depths");
        const le::StaCornerId corner = view.root().get_sta_scenario(f.scenario)->corner;
        const auto &listed = view.root().get_sta_corner_depth_derates(corner);
        const std::vector made(listed.begin(), listed.end());
        le::StaDepthDerateData d = random_table();
        d.corner = corner;
        if (made.size() < 3 || pick(3) == 0)
            ASSERT_TRUE(view.create_sta_depth_derate(d));
        else if (const auto id = made[pick(made.size())]; pick(2))
            ASSERT_TRUE(view.delete_sta_depth_derate(id));
        else
            ASSERT_TRUE(view.update_sta_depth_derate(id, {.cells = d.cells, .kind = d.kind, .early_late = d.early_late, .rf = d.rf, .part = d.part, .depths = d.depths, .distances = d.distances, .values = d.values}));
    }

    void edit(Edited &f, std::mt19937 &random, int gates, int flops)
    {
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        const auto net = [&]
        {
            switch (pick(5))
            {
            case 0:
                return std::format("k{}", pick(6));
            case 1:
                return std::format("q{}", pick(static_cast<std::size_t>(flops)));
            case 2:
                return std::string(std::vector{"d0", "y1", "div", "clk"}[pick(4)]);
            default:
                return std::format("n{}", pick(static_cast<std::size_t>(gates)));
            }
        };
        // One that isn't deleted.
        const auto one_of = [&](char kind, int count)
        {
            for (std::size_t i = pick(static_cast<std::size_t>(count));; ++i)
                if (const std::string name = std::format("{}{}", kind, i % static_cast<std::size_t>(count)); f.netlist->find_instance(name) != sta::netlist::none)
                    return name;
        };
        const auto gate = [&] { return one_of('g', gates); };
        const auto flop = [&] { return one_of('r', flops); };
        const auto input = [&] { return std::format("d{}", pick(3)); };
        const auto output = [&] { return std::format("y{}", pick(2)); };
        const double x = 0.01 * static_cast<double>(1 + pick(20));
        const auto sdc = [&](const std::string &command)
        {
            SCOPED_TRACE(command);
            f.sdc({command.c_str()});
        };
        if (f.crosstalk && pick(3) == 0)
        {
            const auto flat = [&] { return f.netlist->net_occurrence(f.netlist->find_net(net())); };
            switch (pick(8))
            {
            case 0:
                f.option("crosstalk_passes", std::to_string(1 + pick(3)));
                break;
            case 1:
                f.option("crosstalk_min_share", pick(2) ? "0.2" : "0.03");
                break;
            case 2:
                f.option("crosstalk_small_chance", std::vector{"0", "0.02", "0.1", "1"}[pick(4)]);
                break;
            case 3:
                f.option("crosstalk_any_time", pick(2) ? "1" : "0");
                break;
            case 4:
                f.option("crosstalk", pick(3) ? "1" : "0");
                break;
            case 5:
                ASSERT_TRUE(f.session.write("exclusion").create_sta_crosstalk_ignore({.scenario = f.scenario, .nets = {flat(), flat(), flat()}, .neighbours = {flat(), flat(), flat()}}));
                break;
            case 6:
                sdc(std::format("set_clock_groups -{} -group clk -group half", pick(2) ? "asynchronous" : "physically_exclusive"));
                break;
            default:
                sdc(std::format("set_timing_derate -late -dynamic {} [get_nets {}]", 1 + 10 * x, net()));
            }
            return;
        }
        if (f.statistical && pick(8) == 0)
        {
            using enum le::StaRiseFall;
            const std::string cell = std::vector{"NAND2_X*", "DFF_X1", "CKBUF*", "*/INV_X1", "X*"}[pick(5)];
            le::ext::WriteView view = f.session.write("variation");
            const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
            const auto &made = view.root().get_sta_corner_cell_variations(corner);
            const std::vector ids(made.begin(), made.end());
            const auto id = ids.empty() ? le::StaCellVariationId{} : ids[pick(ids.size())];
            switch (pick(7))
            {
            case 4:
                ASSERT_TRUE(sta::model::set_option(view, "statistical_transitions", pick(3) ? "true" : "false"));
                break;
            case 0:
                ASSERT_TRUE(sta::model::set_option(view, "statistical_timing", pick(4) ? pick(2) ? "on" : "auto" : "off"));
                break;
            case 1:
                ASSERT_TRUE(sta::model::set_option(view, "statistical_sigmas", pick(2) ? "3" : "1.5"));
                break;
            case 2:
                if (!ids.empty())
                    ASSERT_TRUE(view.update_sta_cell_variation(id, {.ratio = 0.3 * x}));
                break;
            case 3:
                if (ids.size() > 1)
                    ASSERT_TRUE(view.delete_sta_cell_variation(id));
                break;
            default:
                ASSERT_TRUE(view.create_sta_cell_variation({.corner = corner, .cells = {cell}, .rf = std::vector{BOTH, RISE, FALL}[pick(3)], .ratio = 0.3 * x}));
            }
            return;
        }
        // Where cells are, which changes nothing without derates by distance.
        const bool places = f.depths || f.distances;
        if (!f.placements.empty() && pick(places ? 5 : 12) == 0)
        {
            le::ext::WriteView view = f.session.write("move");
            const le::PlacementId id = f.placements[pick(f.placements.size())];
            if (places && pick(6) == 0)
                (void)view.delete_placement(id);
            else
                (void)view.update_placement(id, {.location = f.anywhere(random)});
            return;
        }
        if (f.depths && pick(8) == 0)
        {
            edit_depths(f, random);
            return;
        }
        if (f.distances && pick(20) == 0)
        {
            f.option("aocv_default_distance", pick(2) ? "0" : "70");
            return;
        }
        // In the block, or in one place it is used at.
        if (f.block.valid() && pick(8) == 0)
        {
            const std::string in = std::format("u{}/", pick(2)), inner = std::format("m{}", pick(5));
            switch (pick(7))
            {
            case 0:
            case 1:
                f.wire(in + inner, 100.0 * static_cast<double>(1 + pick(30)), ff * static_cast<double>(1 + pick(30)), f.crosstalk ? ff * static_cast<double>(1 + pick(9)) : 0, net());
                break;
            case 2:
                f.swap("g0", pick(2) ? "NAND2_X4" : "NAND2_X1", f.block);
                break;
            case 3:
                f.swap("r1", pick(2) ? "DFF_X4" : "DFF_X1", f.block);
                break;
            case 4:
            {
                le::ext::WriteView view = f.session.write("in the block");
                f.connect(view, "g2", "B", pick(2) ? "a" : "b", f.block);
                break;
            }
            case 5:
                sdc(std::format("set_timing_derate -late {} [get_cells {}g{}]", 1 + x, in, pick(5)));
                break;
            default:
                sdc(std::format("set_multicycle_path 2 -through [get_pins {}g{}/Z]", in, pick(5)));
            }
            return;
        }
        // The connections: other loads, and buffers put in and taken out.
        if (pick(4) == 0)
        {
            const auto shift = [&](le::ext::WriteView &view, const std::string &at, const std::string &pin)
            {
                const auto i = static_cast<std::size_t>(std::atoi(at.c_str() + 1));
                // Mostly from a gate before it, so that few loops come about.
                const std::string from = pick(12) == 0 ? net() : i && pick(4) ? std::format("n{}", pick(i)) : std::format("q{}", pick(static_cast<std::size_t>(flops)));
                f.connect(view, at, pin, from);
            };
            le::ext::WriteView view = f.session.write("connections");
            const le::Root &root = view.root();
            std::vector<std::string> buffers;
            for (const le::InstanceId id : root.get_schematic_instances(f.schematic))
                if (root.get_instance(id)->name[0] == 'b')
                    buffers.push_back(root.get_instance(id)->name);
            // Taken out, with its loads put on its input's net or left open, and maybe its net too.
            const auto take_out = [&](const std::string &name, const std::string &output, bool with_net)
            {
                const le::InstanceId at = root.get_instance_by_name(f.schematic, name);
                const le::PinId in = root.get_pin_by_name(at, name[0] == 'r' ? "D" : "A");
                const le::NetId before = in.valid() ? root.get_pin(in)->net : le::NetId{};
                if (root.get_net(before) && pick(4)) // (its Net may be deleted)
                    for (const auto &[instance, pin] : f.loads(output))
                        if (root.get_instance_by_name(f.schematic, instance).valid())
                            f.connect(view, instance, pin, root.get_net(before)->name);
                ASSERT_TRUE(view.delete_instance(at));
                if (with_net)
                    ASSERT_TRUE(view.delete_net(root.get_net_by_name(f.schematic, output)));
            };
            const auto left = [&](char kind) { return std::ranges::count_if(root.get_schematic_instances(f.schematic), [&](le::InstanceId id) { return root.get_instance(id)->name[0] == kind; }); };
            switch (const auto kind = pick(16); kind)
            {
            case 0:
            case 1:
            case 2:
                shift(view, gate(), "A");
                break;
            case 3:
                // A register's data, or now and then its clock.
                if (const std::string r = flop(); root.get_pin_by_name(root.get_instance_by_name(f.schematic, r), "D").valid())
                    f.connect(view, r, "D", pick(8) ? std::format("n{}", pick(static_cast<std::size_t>(gates))) : "");
                break;
            case 4:
                if (const std::string r = flop(); root.get_pin_by_name(root.get_instance_by_name(f.schematic, r), "CK").valid())
                    f.connect(view, r, "CK", std::format("k{}", pick(6)));
                break;
            case 5:
                // Left open, or from something else than one driver.
                f.connect(view, gate(), pick(3) ? "A" : "Z", pick(2) ? "" : std::format("n{}", pick(static_cast<std::size_t>(gates))));
                break;
            case 6:
            case 7:
                if (!buffers.empty())
                {
                    const std::string name = buffers[pick(buffers.size())];
                    take_out(name, name + "_z", pick(2));
                    break;
                }
                [[fallthrough]];
            case 12:
            case 13:
            case 14:
                // Gates, now and then a lot of them.
                for (std::size_t i = 0, n = pick(5) ? 1 + pick(3) : 12; i < n && left('g') > gates / 3; ++i)
                    if (const std::string name = gate(); root.get_instance_by_name(f.schematic, name).valid())
                        take_out(name, "n" + name.substr(1), false);
                break;
            case 15:
                if (left('r') > flops / 2)
                {
                    const std::string name = flop();
                    take_out(name, "q" + name.substr(1), false);
                }
                break;
            default:
            {
                const std::string from = net();
                auto loads = f.loads(from);
                std::ranges::shuffle(loads, random);
                loads.resize(std::min<std::size_t>(loads.size(), 1 + pick(3)));
                std::string name = "b0";
                for (int i = 1; root.get_net_by_name(f.schematic, name + "_z").valid(); ++i)
                    name = std::format("b{}", i);
                f.buffer(view, name, from, loads, from[0] == 'k' ? "CKBUF_X1" : pick(2) ? "BUF_X1" : "BUF_X2");
            }
            }
            return;
        }
        switch (pick(45))
        {
        case 41:
        case 42:
        case 43:
        case 44:
            override_one(f, random, gate(), flop(), net());
            break;
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        {
            const std::string name = net();
            const double ohms = pick(4) ? 100.0 * static_cast<double>(1 + pick(30)) : 0, farads = ff * static_cast<double>(1 + pick(30));
            if (f.crosstalk)
                f.wire(name, ohms, farads, ff * static_cast<double>(1 + pick(12)), net());
            else
                f.wire(name, ohms, farads);
            break;
        }
        case 6:
            sdc(std::format("set_load {} [get_ports {}]", x / 10, output()));
            break;
        case 7:
            sdc(std::format("set_load {} [get_nets {}]", x / 10, net()));
            break;
        case 8:
            sdc(std::format("set_input_delay {} -clock clk [get_ports {}]", x, input()));
            break;
        case 9:
            sdc(std::format("set_output_delay {} -clock clk [get_ports {}]", x, output()));
            break;
        case 10:
            sdc(std::format("set_input_transition {} [get_ports {}]", x, pick(4) ? input() : "clk"));
            break;
        case 11:
            sdc(std::format("set_driving_cell -lib_cell {} [get_ports {}]", pick(2) ? "INV_X1" : "BUF_X1", input()));
            break;
        case 12:
            sdc(std::format("set_drive {} [get_ports {}]", x, input()));
            break;
        case 13:
            sdc(std::format("set_false_path -from [get_cells {}]", flop()));
            break;
        case 14:
            sdc(std::format("set_multicycle_path 2 -to [get_ports {}]", output()));
            break;
        case 15:
            sdc(std::format("set_false_path -through [get_pins {}/Z]", gate()));
            break;
        case 16:
            sdc(std::format("set_timing_derate -late {} [get_cells {}]", 1 + x, pick(2) ? gate() : std::format("c{}", pick(6))));
            break;
        case 17:
            sdc(std::format("set_clock_latency -source -late {} clk", x));
            break;
        case 18:
            sdc(std::format("set_clock_uncertainty {} [get_clocks clk]", x));
            break;
        case 19:
            sdc(std::format("set_case_analysis {} [get_ports {}]", pick(2), input()));
            break;
        case 20:
            sdc(std::format("set_ideal_network{} [get_ports {}]", pick(2) ? " -no_propagate" : "", input()));
            break;
        case 21:
            sdc(std::format("set_disable_timing [get_cells {}]", gate()));
            break;
        case 22:
            sdc(std::format("set_max_delay {} -to [get_ports {}]", x, output()));
            break;
        case 23:
            f.option("coupling_cap_factor", pick(2) ? "1.5" : "1");
            break;
        case 24:
            f.option("shared_clock_credit", pick(3) ? "1" : "0");
            break;
        case 25:
        {
            // The generated update commands' way.
            le::ext::WriteView view = f.session.write("value");
            const auto &delays = view.root().get_sta_mode_io_delays(f.mode);
            const std::vector ids(delays.begin(), delays.end());
            if (ids.empty())
                break; // all undone
            ASSERT_TRUE(view.update_sta_io_delay(ids[pick(ids.size())], {.value = x * ns}));
            break;
        }
        case 26:
        {
            // Linked again.
            le::ext::WriteView view = f.session.write("cut");
            const auto id = view.root().get_instance_by_name(f.schematic, gate());
            ASSERT_TRUE(view.delete_instance(id));
            view.fail(); // taken back, so nothing changed after all
            break;
        }
        case 31:
        case 32:
        case 33:
        case 34:
        case 35:
        {
            // Another size of one to three cells, or of the clock's.
            le::ext::WriteView view = f.session.write("resize");
            for (std::size_t i = 0, n = 1 + pick(3); i < n; ++i)
            {
                const std::string name = pick(4) ? gate() : pick(3) ? flop() : std::format("c{}", pick(6));
                const le::Root &root = view.root();
                const std::string cell = root.get_design(root.get_instance(root.get_instance_by_name(f.schematic, name))->reference_design)->name;
                f.swap(view, name, cell.substr(0, cell.find('_')) + std::vector{"_X1", "_X3", "_X4"}[pick(3)]);
            }
            break;
        }
        case 36:
            // By library cell: which cells it counts for changes with their sizes.
            sdc(pick(3) ? std::format("set_timing_derate -late {} [get_lib_cells */{}_X{}]", 1 + x, pick(2) ? "NAND2" : "DFF", pick(2) ? 1 : 4)
                        : std::format("set_disable_timing -from A [get_lib_cells */{}_X{}]", pick(2) ? "NAND2" : "NOR2", pick(2) ? 3 : 4));
            break;
        case 27:
            sdc(pick(2) ? "set_clock_groups -asynchronous -group clk -group half" : "set_false_path -from [get_clocks half] -to [get_clocks clk]");
            break;
        case 28:
            sdc(std::format("set_max_time_borrow {} [get_clocks clk]", x));
            break;
        case 39:
            sdc(std::format("set_clock_gating_check -{} {}{}", pick(2) ? "setup" : "hold", x, pick(2) ? "" : " [get_clocks clk]"));
            break;
        case 40:
            sdc(std::format("set_clock_gating_check -{} -setup {} [get_cells c{}]", pick(2) ? "high" : "low", x, 1 + pick(5)));
            break;
        case 37:
        case 38:
            sdc(std::format("set_data_check {} -from [get_pins {}/{}] -to [get_pins {}/A]", pick(2) ? x : -x, pick(3) ? gate() : flop(), pick(3) ? "Z" : "A", gate()));
            break;
        case 29:
            sdc(std::format("group_path -name g{} -to [get_ports {}]", pick(3), output()));
            break;
        default:
            sdc(std::format("set_clock_transition {} [get_clocks clk]", x));
        }
    }
}

// Kept results, held by nobody or by someone, follow each edit, in two scenarios;
// and those held stay as they were. With crosstalk, its passes too.
class IncrementalEdits : public testing::TestWithParam<std::tuple<std::string, bool, bool>>
{
};
INSTANTIATE_TEST_SUITE_P(Designs, IncrementalEdits, testing::Combine(testing::Values("Registers", "Latches", "Blocks"), testing::Bool(), testing::Bool()),
                         [](const auto &info)
                         { return std::get<0>(info.param) + (std::get<1>(info.param) ? "Crosstalk" : "") + (std::get<2>(info.param) ? "Statistical" : ""); });

INSTANTIATE_TEST_SUITE_P(Currents, IncrementalEdits, testing::Combine(testing::Values("RegistersCurrents", "LatchesCurrents", "BlocksCurrents"), testing::Bool(), testing::Values(false)),
                         [](const auto &info)
                         { return std::get<0>(info.param) + (std::get<1>(info.param) ? "Crosstalk" : ""); });

// With the libraries' moments.
INSTANTIATE_TEST_SUITE_P(Moments, IncrementalEdits, testing::Combine(testing::Values("RegistersMoments", "LatchesMoments", "BlocksMoments"), testing::Bool(), testing::Values(true)),
                         [](const auto &info)
                         { return std::get<0>(info.param) + (std::get<1>(info.param) ? "Crosstalk" : ""); });

// With depth derates, and every cell somewhere.
INSTANTIATE_TEST_SUITE_P(Depths, IncrementalEdits, testing::Combine(testing::Values("RegistersDepths", "LatchesDepths", "BlocksDepths"), testing::Bool(), testing::Values(false)),
                         [](const auto &info)
                         { return std::get<0>(info.param) + (std::get<1>(info.param) ? "Crosstalk" : ""); });

// With statistical timing by the libraries' tables by distance, and every cell somewhere.
INSTANTIATE_TEST_SUITE_P(Distances, IncrementalEdits, testing::Combine(testing::Values("RegistersDistances", "LatchesDistances", "BlocksDistances"), testing::Bool(), testing::Values(true)),
                         [](const auto &info)
                         { return std::get<0>(info.param) + (std::get<1>(info.param) ? "Crosstalk" : ""); });

TEST_P(IncrementalEdits, SameAsAFullRun)
{
    const auto &[design, crosstalk, statistical] = GetParam();
    const bool currents = design.ends_with("Currents"), depths = design.ends_with("Depths"), moments = design.ends_with("Moments"), distances = design.ends_with("Distances");
    const std::string kind = design.substr(0, design.size() - (currents ? 8 : depths ? 6 : moments ? 7 : distances ? 9 : 0));
    std::size_t errors = 0, updated[4] = {}, steps = 0, disturbed = 0;
    // STA_SEEDS=400 for a longer search.
    const char *seeds = std::getenv("STA_SEEDS");
    for (unsigned seed = 1, last = seeds ? static_cast<unsigned>(std::atoi(seeds)) : 2; seed <= last; ++seed)
    {
        SCOPED_TRACE(std::format("seed {}", seed));
        std::mt19937 random(seed);
        constexpr int gates = 60, flops = 12;
        const std::string name = std::format("edits{}", seed);
        Edited f(name, random_design(name, random, gates, flops, kind == "Latches", kind == "Blocks"), moments ? varied_sizes() : distances ? distant_sizes() : sizes(currents));
        const le::StaScenarioId first = f.scenario;
        le::StaScenarioId second;
        {
            le::ext::WriteView view = f.session.write("setup");
            const le::Root &root = view.root();
            const le::LibraryId library = root.get_design(f.top)->library;
            if (kind == "Blocks")
                f.block = root.get_design_schematic(root.get_design_by_name(library, name + "_block"));
            const auto corner = view.create_sta_corner(sta::model::default_corner("other")).value();
            second = view.create_sta_scenario(sta::model::default_scenario("second", f.mode, corner)).value();
            const auto layout = view.create_layout(le::LayoutData{.design = f.top}).value();
            std::vector<le::InstanceId> placed;
            for (const le::InstanceId id : root.get_schematic_instances(f.schematic))
                if (depths || distances || (root.get_instance(id)->name[0] == 'g' && placed.size() < 4))
                    placed.push_back(id);
            for (const le::InstanceId id : placed)
                f.placements.push_back(view.create_placement({.layout = layout,
                                                              .name = root.get_instance(id)->name,
                                                              .reference_design = root.get_instance(id)->reference_design,
                                                              .physical_only = false,
                                                              .placement_status = le::PlacementStatus::PLACED,
                                                              .location = f.anywhere(random)})
                                           .value());
        }
        constrain(f);
        f.option("inc_full_threshold", seed % 4 ? "1" : "0.3");
        if (currents)
            f.option("delay_calc_model", "ccs");
        if ((f.crosstalk = crosstalk))
        {
            f.option("crosstalk", "1");
            for (int i = 0; i < gates; ++i)
                f.wire(std::format("n{}", i), 100 * (1 + i % 9), 4 * ff, (1 + i % 5) * ff, std::format("n{}", i * 7 % gates));
        }
        if ((f.statistical = statistical))
        {
            f.option("statistical_timing", "1");
            for (const le::StaScenarioId s : {second, first})
            {
                f.scenario = s;
                f.vary(0.08);
                f.vary(0.2, {"XOR2*", "DFF*", "LATCH*"});
            }
        }
        if ((f.depths = depths))
        {
            f.option("aocv_enabled", "1");
            for (int i = 0; i < 6; ++i)
                edit_depths(f, random);
        }
        f.distances = distances;
        f.same_as_new();
        std::shared_ptr<const Slacks> held;
        std::vector<double> held_values;
        const auto values = [](const Slacks &s)
        {
            std::vector<double> out;
            for (const EndpointSlack &e : s.endpoints())
                out.push_back(e.slack);
            for (VertexId v = 0; v < s.arrivals().graph().vertices().size(); ++v)
                for (const Arrival &a : s.arrivals().at(v))
                    out.insert(out.end(), {a.v[0][0], a.v[0][1], a.v[1][0], a.v[1][1], s.arrivals().spread(a, 1, 0).variance, s.arrivals().clocks().delays_ptr()->slew(v, 1, 0)});
            return out;
        };
        int undone = 0;
        for (int step = 0; step < 200; ++step)
        {
            SCOPED_TRACE(std::format("step {}", step));
            const auto what = random() % 10;
            if (what < 2 && *f.session.write().undo())
                ++undone;
            else if (what == 2 && undone && *f.session.write().redo())
                --undone;
            else
            {
                if (distances && random() % 30 == 0)
                    f.option("statistical_timing", random() % 3 ? "1" : "0");
                else if (currents && random() % 30 == 0)
                    f.option("delay_calc_model", random() % 3 ? "ccs" : "nldm");
                else if (moments && random() % 30 == 0)
                    f.option("lvf_moments", random() % 3 ? "true" : "false");
                else
                    edit(f, random, gates, flops);
                undone = 0;
            }
            const auto before = f.connections();
            f.relink();
            if (testing::Test::HasFailure())
                return;
            // Mostly the changed nets are extracted again: without a node for each
            // pin there is no timing.
            if (random() % 8)
                for (const auto &[net, pins] : f.connections())
                    if (const auto old = before.find(net); old != before.end() ? old->second != pins && f.wired(net) : random() % 2 == 0)
                        f.wire(net, 100.0 * static_cast<double>(1 + random() % 30), ff * static_cast<double>(1 + random() % 30),
                               f.crosstalk ? ff * static_cast<double>(1 + random() % 12) : 0, std::format("n{}", random() % gates));
            f.scenario = random() % 4 == 0 ? second : first;
            // Sometimes several edits, or only the delays, between two reads.
            if (random() % 5 == 0)
                continue;
            f.same_as_new(random() % 5 != 0);
            if (testing::Test::HasFailure())
                return;
            const auto w = f.worked();
            ++steps;
            std::string refused;
            {
                const le::ext::ReadView view = f.session.read();
                const auto now = f.engine->delay_calc(view, f.scenario);
                if (const auto timed = f.engine->slacks(view, f.scenario); !timed)
                {
                    ++errors;
                    // "the RC of net <name> (..." has no node for a pin of it.
                    const std::string &text = timed.error().text;
                    if (const auto at = text.find("RC of net "); at != std::string::npos)
                        refused = text.substr(at + 10, text.find(' ', at + 10) - at - 10);
                }
                disturbed += now && (*now)->crosstalk_ptr() && !(*now)->crosstalk_ptr()->empty();
            }
            if (!refused.empty() && random() % 3)
                f.wire(refused, 100.0 * static_cast<double>(1 + random() % 30), ff * static_cast<double>(1 + random() % 30),
                       f.crosstalk ? ff * static_cast<double>(1 + random() % 12) : 0, std::format("n{}", random() % gates));
            updated[0] += !w.delays_full;
            updated[1] += !w.clocks_full;
            updated[2] += !w.arrivals_full;
            updated[3] += !w.slacks_full;
            if (held)
            {
                ASSERT_TRUE(std::ranges::equal(values(*held), held_values, [](double a, double b) { return same_bits(a, b); }));
                held = nullptr;
            }
            else if (random() % 3 == 0)
            {
                const le::ext::ReadView view = f.session.read();
                if (const auto now = f.engine->slacks(view, f.scenario))
                {
                    held = *now;
                    held_values = values(*held);
                }
            }
        }
    }
    std::cout << std::format("updated in place of {} steps: delays {}, clocks {}, arrivals {}, slack {}; {} with crosstalk, {} refused\n", steps, updated[0], updated[1], updated[2], updated[3],
                             disturbed, errors);
    for (const std::size_t n : updated)
        EXPECT_GT(n, steps / 5);
    EXPECT_EQ(disturbed > steps / 3, crosstalk);
}

namespace
{
    // `chains` rows of flop, five gates, flop on one clock; y0 and y1 are the
    // first two rows' outputs. The gates' other input is `e`, which so has a load in
    // every row, or with `local` the row's own first net.
    std::string rows(const std::string &name, int chains, const char *cell = "DFF_X1", const char *clock_pin = "CK", bool local = false)
    {
        std::string body = "  wire k0, k1;\n  CKBUF_X1 c0 (.A(clk), .Z(k0));\n  CKBUF_X1 c1 (.A(k0), .Z(k1));\n";
        for (int i = 0; i < chains; ++i)
        {
            body += std::format("  wire a{0}_0, a{0}_1, a{0}_2, a{0}_3, a{0}_4, a{0}_5, q{0};\n  {1} s{0} (.D(d), .{2}(k0), .Q(a{0}_0));\n", i, cell, clock_pin);
            for (int l = 0; l < 5; ++l)
                body += std::format("  NAND2_X1 g{0}_{1} (.A(a{0}_{1}), .B({3}), .Z(a{0}_{2}));\n", i, l, l + 1, local ? std::format("a{}_0", i) : "e");
            body += std::format("  {1} e{0} (.D(a{0}_5), .{2}(k1), .Q(q{0}));\n", i, cell, clock_pin);
        }
        return "module " + name + " (clk, d, e, y0, y1);\n  input clk, d, e;\n  output y0, y1;\n" + body +
               "  BUF_X1 o0 (.A(q0), .Z(y0));\n  BUF_X1 o1 (.A(q1), .Z(y1));\nendmodule\n";
    }

    void constrain_rows(Edited &f, double period = 0.6)
    {
        f.sdc({std::format("create_clock -name clk -period {} [get_ports clk]", period).c_str(), "set_propagated_clock [all_clocks]", "set_input_delay 0.1 -clock clk [get_ports {d e}]",
               "set_output_delay 0.1 -clock clk [get_ports y0]", "set_output_delay 0.1 -clock clk [get_ports y1]", "set_input_transition 0.05 [get_ports {d e clk}]", "set_timing_derate -late 1.05",
               "set_timing_derate -early 0.95"});
    }
}

// A read after a change to one thing the kept results depend on, its undo and
// its redo gives what a new engine gives, and not what was there before. The same
// inside a step that is still open, as in a typed line that edits and then
// reports: the engine isn't told of the change before the step ends.
class FollowsEach : public testing::TestWithParam<bool>
{
};
INSTANTIATE_TEST_SUITE_P(Incremental, FollowsEach, testing::Bool(), [](const auto &info) { return info.param ? "Currents" : "Tables"; });

TEST_P(FollowsEach, Dependency)
{
    Edited f("deps", rows("deps", 4), sizes(GetParam()));
    if (GetParam())
        f.option("delay_calc_model", "ccs");
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    // Every endpoint's slack without pessimism, not only the worst one's.
    f.option("shared_clock_credit_below", "9");
    f.wire("a0_2", 500, 8 * ff);
    f.wire("k1", 300, 8 * ff);
    const auto see = [&]
    {
        std::vector<double> out;
        const Slacks &s = f.slacks();
        for (const EndpointSlack &e : s.endpoints())
            out.push_back(e.slack);
        const auto &delays = *s.arrivals().clocks().delays_ptr();
        for (VertexId v = 0; v < delays.graph().vertices().size(); ++v)
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    out.push_back(delays.slew(v, mm, rf));
        std::ranges::replace_if(out, [](double x) { return !is_set(x); }, -1);
        f.timed = nullptr;
        return out;
    };
    const std::vector<double> base = see();
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> changed = see();
        EXPECT_FALSE(changed == base);
        f.same_as_new();
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_TRUE(see() == base);
        f.same_as_new();
        ASSERT_TRUE(*f.session.write().redo());
        EXPECT_TRUE(see() == changed);
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_TRUE(see() == base);
        {
            const le::ext::Transaction line = f.ctx.transaction("line");
            change();
            EXPECT_TRUE(see() == changed);
        }
        EXPECT_TRUE(see() == changed);
        f.same_as_new();
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_TRUE(see() == base);
    };
    const auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    const auto option = [&](const char *name, const char *value) { return [&f, name, value] { f.option(name, value); }; };
    follows("a data net's RC", [&] { f.wire("a1_3", 800, 12 * ff); });
    follows("a clock net's RC", [&] { f.wire("k0", 200, 12 * ff); });
    follows("RC without resistance", [&] { f.wire("a0_2", 0, 12 * ff); });
    follows("the RC corner's scales",
            [&]
            {
                le::ext::WriteView view = f.session.write("scale");
                ASSERT_TRUE(view.update_rc_corner(f.corner, {.capacitance_scale = 1.5}));
            });
    follows("a port's load", sdc("set_load 0.03 [get_ports y0]"));
    follows("a net's load", sdc("set_load 0.03 [get_nets a2_1]"));
    follows("an ideal net", sdc("set_ideal_network -no_propagate [get_nets a0_2]"));
    follows("an input's transition", sdc("set_input_transition 0.2 [get_ports e]"));
    follows("the clock port's transition", sdc("set_input_transition 0.2 [get_ports clk]"));
    follows("a driving cell", sdc("set_driving_cell -lib_cell INV_X1 [get_ports e]"));
    follows("a drive", sdc("set_drive 2 [get_ports e]"));
    follows("an input delay", sdc("set_input_delay 0.2 -clock clk [get_ports e]"));
    follows("an output delay", sdc("set_output_delay 0.2 -clock clk [get_ports y1]"));
    follows("a derate on everything", sdc("set_timing_derate -late 1.2"));
    follows("a derate on a data cell", sdc("set_timing_derate -late 1.2 [get_cells g1_2]"));
    follows("a derate on a clock cell", sdc("set_timing_derate -late 1.2 [get_cells c1]"));
    follows("the period", sdc("create_clock -name clk -period 0.9 [get_ports clk]"));
    follows("a source latency", sdc("set_clock_latency -source -late 0.1 clk"));
    follows("an ideal clock", sdc("set_clock_latency 0.1 clk"));
    follows("an uncertainty", sdc("set_clock_uncertainty 0.05 [get_clocks clk]"));
    follows("a false path", sdc("set_false_path -to [get_pins e1/D]"));
    follows("a multicycle", sdc("set_multicycle_path 2 -from [get_cells s2]"));
    follows("a maximum delay", sdc("set_max_delay 0.1 -to [get_ports y0]"));
    follows("a constant", sdc("set_case_analysis 0 [get_ports e]"));
    follows("a disabled cell", sdc("set_disable_timing [get_cells g3_3]"));
    follows("a data check", sdc("set_data_check 0.1 -from [get_pins g1_3/A] -to [get_pins g2_1/A]"));
    // (Each field of an override is in overrides_test.cpp.)
    const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
    const auto delay = [&](le::StaArcKind kind, const char *from, const char *to, bool add)
    {
        return [&f, pin, kind, from, to, add]
        {
            ASSERT_TRUE(f.session.write("override").create_sta_delay_override(
                {.scenario = f.scenario, .kind = kind, .from = pin(from), .to = pin(to), .add = add, .value = 0.07 * ns}));
        };
    };
    follows("an overridden cell delay", delay(le::StaArcKind::CELL, "g1_2/A", "g1_2/Z", false));
    follows("an overridden net delay", delay(le::StaArcKind::NET, "g1_2/Z", "g1_3/A", false));
    follows("an overridden increment on a clock", delay(le::StaArcKind::CELL, "c1/A", "c1/Z", true));
    follows("an overridden transition", [&] { ASSERT_TRUE(f.session.write("override").create_sta_transition_override({.scenario = f.scenario, .pin = pin("g1_2/A"), .value = 0.3 * ns})); });
    follows("an overridden check",
            [&]
            {
                ASSERT_TRUE(f.session.write("override").create_sta_check_override(
                    {.scenario = f.scenario, .check = le::StaLibraryCheck::SETUP, .from = pin("e1/CK"), .to = pin("e1/D"), .value = 0.07 * ns}));
            });
    follows("shared_clock_credit", option("shared_clock_credit", "false"));
    follows("shared_clock_credit_below", option("shared_clock_credit_below", "0"));
    follows("the wire model", option("wire_delay_model", "elmore"));
    follows("a gate's size", [&] { f.swap("g1_2", "NAND2_X4"); });
    follows("a gate's size, measured another way", [&] { f.swap("g0_1", "NAND2_X3"); });
    follows("a launching register's size", [&] { f.swap("s1", "DFF_X4"); });
    follows("a capturing register's size", [&] { f.swap("e2", "DFF_X3"); });
    follows("a clock buffer's size", [&] { f.swap("c1", "CKBUF_X4"); });
    follows("a port's buffer's size", [&] { f.swap("o0", "BUF_X2"); });
    follows("the netlist",
            [&]
            {
                le::ext::WriteView view = f.session.write("cut");
                ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "g2_4")));
            });
    const auto take_out = [&](std::vector<std::pair<std::string, std::string>> cells, bool join, bool nets = false)
    {
        return [&f, cells, join, nets]
        {
            le::ext::WriteView view = f.session.write("take out");
            f.take_out(view, cells, join, nets);
        };
    };
    follows("a gate deleted, its loads moved", take_out({{"g2_2", "a2_3"}}, true));
    follows("a gate deleted with its net", take_out({{"g2_2", "a2_3"}}, true, true));
    follows("gates deleted together", take_out({{"g2_2", "a2_3"}, {"g1_3", "a1_4"}, {"g2_3", "a2_4"}}, true, true));
    follows("a gate with RC after it deleted", take_out({{"g0_1", "a0_2"}}, false));
    follows("the gate before an endpoint deleted", take_out({{"g1_4", "a1_5"}}, true));
    follows("a clock buffer deleted", take_out({{"c1", "k1"}}, true));
    follows("a port's buffer deleted", take_out({{"o0", "y0"}}, false));
    follows("a register deleted",
            [&]
            {
                le::ext::WriteView view = f.session.write("delete");
                ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "e1")));
            });
    follows("a gate made again as another",
            [&]
            {
                le::ext::WriteView view = f.session.write("again");
                f.take_out(view, {{"g2_2", "a2_3"}});
                f.add(view, "g2_2", "XOR2_X1", {{"A", "a2_2"}, {"B", "e"}, {"Z", "a2_3"}});
            });
    const auto connect = [&](const char *instance, const char *pin, const char *net)
    {
        return [&f, instance, pin, net]
        {
            le::ext::WriteView view = f.session.write("connect");
            f.connect(view, instance, pin, net);
        };
    };
    follows("a data pin's net", connect("g1_3", "B", "a3_1"));
    follows("a data pin left open", connect("g1_3", "A", ""));
    follows("a register's data", connect("e1", "D", "a2_2"));
    follows("a register's clock", connect("s2", "CK", "clk"));
    follows("a register without a clock", connect("s2", "CK", ""));
    follows("a clock buffer's net", connect("c1", "A", "clk"));
    follows("a pin that closes a loop", connect("g1_1", "B", "a1_4"));
    follows("an output left open", connect("g1_1", "Z", ""));
    follows("a second driver", connect("g1_1", "Z", "a2_2"));
    follows("the net of an output port", connect("o0", "A", "q2"));
    follows("a buffer in a data net",
            [&]
            {
                le::ext::WriteView view = f.session.write("buffer");
                f.buffer(view, "b1", "a1_2", {{"g1_2", "A"}});
            });
    follows("a buffer in a clock net",
            [&]
            {
                le::ext::WriteView view = f.session.write("buffer");
                f.buffer(view, "b1", "k0", {{"s1", "CK"}, {"s3", "CK"}}, "CKBUF_X1");
            });
    follows("a load more",
            [&]
            {
                le::ext::WriteView view = f.session.write("buffer");
                f.buffer(view, "b1", "a1_2", {});
            });
    follows("a register more",
            [&]
            {
                le::ext::WriteView view = f.session.write("register");
                f.add(view, "r1", "DFF_X1", {{"D", "a1_4"}, {"CK", "k0"}});
            });
    if (!GetParam())
        return;
    follows("the delay calculation", option("delay_calc_model", "nldm"));
    // Same tables, pins and currents: only what its input takes as it switches is another.
    follows("a receiver behind a wire", [&] { f.swap("g0_2", "NAND2_X7"); });
    follows("a receiver without one", [&] { f.swap("g1_3", "NAND2_X7"); });
    // The receiver's capacitance goes by what it drives.
    follows("what a receiver drives", [&] { f.wire("a0_3", 300, 20 * ff); });
    follows("what a receiver drives, without resistance", [&] { f.wire("a1_4", 0, 20 * ff); });
    // Neither net's load changes: what the moved output drives does.
    follows("the net a receiver drives", connect("g1_1", "Z", "q3"));
}

// The same of a library, which isn't undone: timed after each of two edits in one
// open step, then after it.
TEST(Incremental, FollowsALibraryInAnOpenStep)
{
    Edited f("deps", rows("deps", 4), sizes());
    constrain_rows(f);
    const auto worst = [&] { return f.slacks().summary(late).worst; };
    const double base = worst();
    const auto load = [&](double farads)
    {
        le::ext::WriteView view = f.session.write("library");
        const le::Root &root = view.root();
        std::vector<le::LibertyPinId> pins;
        root.for_each_liberty_pin_id(
            [&](le::LibertyPinId id)
            {
                if (const le::LibertyPinData &pin = *root.get_liberty_pin(id); pin.name == "A" && root.get_liberty_cell(pin.cell)->name == "NAND2_X1")
                    pins.push_back(id);
            });
        ASSERT_FALSE(pins.empty());
        for (const le::LibertyPinId id : pins)
            ASSERT_TRUE(view.update_liberty_pin(id, {.capacitance = farads, .rise_capacitance = farads, .fall_capacitance = farads}));
    };
    double heavy = 0, heavier = 0;
    {
        const le::ext::Transaction line = f.ctx.transaction("line");
        load(20 * ff);
        heavy = worst();
        load(40 * ff);
        heavier = worst();
    }
    EXPECT_LT(heavy, base);
    EXPECT_LT(heavier, heavy);
    EXPECT_EQ(worst(), heavier);
    f.same_as_new();
}

// Constraints and RC that name what an edit to the connections added, or took
// other pins from, count from then on, and no more once it is gone.
TEST(Incremental, SettingsOnWhatWasAdded)
{
    Edited f("added", rows("added", 4), sizes());
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    f.option("shared_clock_credit_below", "9");
    f.wire("a1_2", 500, 8 * ff);
    f.wire("a2_2", 400, 6 * ff);
    const auto see = [&]
    {
        f.same_as_new();
        std::vector<double> out;
        const le::ext::ReadView view = f.session.read();
        if (const auto s = f.engine->slacks(view, f.scenario))
            for (const EndpointSlack &e : (*s)->endpoints())
                out.push_back(e.slack);
        return out;
    };
    const auto plain = see();
    ASSERT_FALSE(plain.empty());
    const auto connect = [&](const char *instance, const char *pin, const char *net)
    {
        le::ext::WriteView view = f.session.write("connect");
        f.connect(view, instance, pin, net);
    };
    // The RC of a net that lost a pin, and of one with a pin it has no node for,
    // which can't be timed; then with the pin back where the RC knows it.
    connect("g1_2", "A", "a2_2");
    EXPECT_TRUE(see().empty());
    connect("g1_2", "A", "a3_2");
    const auto elsewhere = see();
    EXPECT_FALSE(elsewhere.empty() || elsewhere == plain);
    connect("g1_2", "A", "a1_2");
    EXPECT_TRUE(see() == plain);

    {
        le::ext::WriteView view = f.session.write("buffer");
        f.buffer(view, "b1", "a1_3", {{"g1_3", "A"}});
    }
    f.relink();
    const auto buffered = see();
    EXPECT_FALSE(buffered == plain);
    int steps = 0;
    auto last = buffered;
    const auto follows = [&](const char *what, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        ++steps;
        const auto changed = see();
        EXPECT_FALSE(changed.empty() || changed == last);
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_TRUE(see() == last);
        ASSERT_TRUE(*f.session.write().redo());
        EXPECT_TRUE(see() == changed);
        last = changed;
    };
    const auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    follows("RC on the new net", [&] { f.wire("b1_z", 300, 9 * ff); });
    follows("the new cell's size", [&] { f.swap("b1", "BUF_X2"); });
    follows("a derate on the new cell", sdc("set_timing_derate -late 1.4 [get_cells b1]"));
    follows("a load on the new net", sdc("set_load 0.03 [get_nets b1_z]"));
    follows("an exception through it", sdc("set_multicycle_path 2 -through [get_pins b1/Z]"));
    follows("the new cell disabled", sdc("set_disable_timing [get_cells b1]"));
    // All of it goes with the cell, and comes back with it.
    const auto all = last;
    for (int i = 0; i < steps; ++i)
        ASSERT_TRUE(*f.session.write().undo());
    EXPECT_TRUE(see() == buffered);
    ASSERT_TRUE(*f.session.write().undo());
    EXPECT_TRUE(see() == plain);
    for (int i = 0; i <= steps; ++i)
    {
        ASSERT_TRUE(*f.session.write().redo());
        see();
    }
    EXPECT_FALSE(*f.session.write().redo());
    EXPECT_TRUE(see() == all);
    {
        le::ext::WriteView view = f.session.write("take out");
        f.connect(view, "g1_3", "A", "a1_3");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "b1")));
    }
    EXPECT_FALSE(see() == all);
}

// What needs other constraints to count: an ideal clock's transition, an ideal
// net's transition and latency, drives for one clock, a clock used as data, a
// port's fanout, path groups and the libraries.
TEST(Incremental, FollowsWhatOtherConstraintsMakeCount)
{
    std::string design = rows("others", 3);
    design.replace(design.find("  BUF_X1 o0 (.A(q0)"), 19, "  wire g;\n  NAND2_X1 cg (.A(clk), .B(q0), .Z(g));\n  BUF_X1 o0 (.A(g)");
    Edited f("others", design);
    f.sdc({"create_clock -name clk -period 0.9 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports {d e}]", "set_output_delay 0.1 -clock clk [get_ports y0]",
           "set_output_delay 0.1 -clock clk [get_ports y1]", "set_ideal_network -no_propagate [get_nets a1_2]", "set_input_transition 0.05 [get_ports {d e}]"});
    f.option("inc_full_threshold", "1");
    f.option("shared_clock_credit_below", "9");
    const auto see = [&]
    {
        std::vector<double> out;
        const Slacks &s = f.slacks();
        for (const EndpointSlack &e : s.endpoints())
            out.insert(out.end(), {e.slack, static_cast<double>(e.group)});
        const auto &delays = *s.arrivals().clocks().delays_ptr();
        for (VertexId v = 0; v < delays.graph().vertices().size(); ++v)
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                    out.push_back(delays.slew(v, mm, rf));
        for (Index net = 0; net < delays.graph().netlist().nets().size(); ++net)
            out.push_back(delays.fanout(net));
        out.push_back(static_cast<double>(s.arrivals().size()));
        std::ranges::replace_if(out, [](double x) { return !is_set(x); }, -1);
        f.timed = nullptr;
        return out;
    };
    const std::vector<double> base = see();
    for (const char *command :
         {"set_clock_transition 0.2 [get_clocks clk]", "set_ideal_transition 0.2 [get_pins g1_2/A]", "set_ideal_latency 0.2 [get_pins g1_2/A]",
          "set_input_transition 0.3 -clock clk [get_ports e]", "set_driving_cell -lib_cell INV_X1 -clock clk [get_ports e]", "set_port_fanout_number 7 [get_ports y1]",
          "set_sense -type data -stop_propagation [get_pins cg/Z]", "group_path -name late -to [get_ports y1]", "set_propagated_clock clk",
          "set_clock_latency 0.1 [get_pins c1/A]", "set_clock_uncertainty 0.07 [get_pins c1/Z]", "set_clock_jitter -clock clk -cycle 0.02"})
    {
        SCOPED_TRACE(command);
        f.sdc({command});
        const std::vector<double> changed = see();
        EXPECT_FALSE(changed == base);
        f.same_as_new();
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_TRUE(see() == base);
        f.same_as_new();
        ASSERT_TRUE(*f.session.write().redo());
        EXPECT_TRUE(see() == changed);
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_TRUE(see() == base);
    }
}

// Which lookups are said to be extrapolated follows its option.
TEST(Incremental, FollowsTheExtrapolationWarning)
{
    Edited f("beyond", rows("beyond", 3));
    constrain_rows(f);
    f.sdc({"set_load 0.3 [get_ports y0]"});
    const auto beyond = [&]
    {
        const std::size_t out = f.slacks().arrivals().clocks().delays_ptr()->stats().extrapolated_edges;
        f.timed = nullptr;
        f.same_as_new();
        return out;
    };
    const std::size_t some = beyond();
    EXPECT_GT(some, 0u);
    f.option("table_extrapolation_warn", "50");
    EXPECT_EQ(beyond(), 0u);
    ASSERT_TRUE(*f.session.write().undo());
    EXPECT_EQ(beyond(), some);
}

// One net's RC works out the few vertices after it, an endpoint's constraint
// no delay, and a change that alters nothing no arrival.
TEST(Incremental, ALocalEditWorksOutItsConeOnly)
{
    Edited f("cone", rows("cone", 40));
    constrain_rows(f);
    f.same_as_new();
    EXPECT_TRUE(f.worked().delays_full && f.worked().clocks_full && f.worked().arrivals_full && f.worked().slacks_full);
    f.wire("a7_4", 400, 9 * ff);
    f.same_as_new();
    auto w = f.worked();
    EXPECT_FALSE(w.delays_full || w.clocks_full || w.arrivals_full || w.slacks_full);
    EXPECT_GT(w.delays, 0u);
    EXPECT_LT(w.delays, 12u);
    EXPECT_GT(w.arrivals, 0u);
    EXPECT_LT(w.arrivals, 12u);
    EXPECT_LT(w.required, 40u);
    f.sdc({"set_output_delay 0.15 -clock clk [get_ports y0]"});
    f.same_as_new();
    w = f.worked();
    EXPECT_FALSE(w.delays_full || w.arrivals_full || w.slacks_full);
    EXPECT_EQ(w.delays, 0u);
    EXPECT_EQ(w.arrivals, 0u);
    EXPECT_LT(w.required, 40u);
}

// Another size of a cell: the netlist and its graph stay, and only what comes
// after its inputs' drivers is worked out.
TEST(Incremental, AResizeWorksOutItsConeOnly)
{
    Edited f("resize", rows("resize", 40), sizes());
    constrain_rows(f);
    f.same_as_new();
    const auto graph = [&]
    {
        const le::ext::ReadView view = f.session.read();
        return f.engine->graph(view)->get();
    };
    const auto *before = graph();
    const auto resize = [&](const char *name, const char *cell, std::size_t most)
    {
        SCOPED_TRACE(name);
        f.swap(name, cell);
        f.same_as_new();
        const auto w = f.worked();
        EXPECT_FALSE(w.delays_full || w.clocks_full || w.arrivals_full || w.slacks_full);
        EXPECT_GT(w.delays, 0u);
        EXPECT_LT(w.delays, most);
        EXPECT_LT(w.arrivals, most);
        EXPECT_EQ(graph(), before);
    };
    resize("g7_3", "NAND2_X4", 60);
    resize("g7_3", "NAND2_X3", 60);
    resize("o1", "BUF_X2", 20);
    // A register loads the clock's net, which every other one is on too.
    f.option("inc_full_threshold", "1");
    f.swap("e9", "DFF_X4");
    f.same_as_new();
    EXPECT_FALSE(f.worked().delays_full || f.worked().arrivals_full || f.worked().slacks_full);
    EXPECT_EQ(graph(), before);
    // Together with another edit, and taken back before anyone looks.
    f.swap("g8_3", "NAND2_X4");
    f.wire("a8_2", 300, 7 * ff);
    f.same_as_new();
    EXPECT_FALSE(f.worked().delays_full);
    f.swap("g9_3", "NAND2_X4");
    ASSERT_TRUE(*f.session.write().undo());
    f.same_as_new();
    EXPECT_EQ(f.worked().delays, 0u);
    // One with another function is linked again.
    f.swap("g8_3", "NOR2_X4");
    f.same_as_new();
    EXPECT_NE(graph(), before);
}

// So do edits to the connections, which patch the graph.
TEST(Incremental, AReconnectWorksOutItsConeOnly)
{
    for (const bool crosstalk : {false, true})
    {
        SCOPED_TRACE(crosstalk);
        const std::string design = crosstalk ? "reconnect_si" : "reconnect";
        Edited f(design, rows(design, 40), sizes());
        constrain_rows(f);
        if (crosstalk)
        {
            for (int i = 0; i < 40; ++i)
                f.wire(std::format("a{}_1", i), 200, 5 * ff, i ? 3 * ff : 0, std::format("a{}_1", i - 1));
            f.option("crosstalk", "1");
        }
        f.same_as_new();
        const auto edit = [&](const char *what, const std::function<void(le::ext::WriteView &)> &change)
        {
            SCOPED_TRACE(what);
            {
                le::ext::WriteView view = f.session.write("edit");
                change(view);
            }
            const auto check = [&]
            {
                f.same_as_new();
                const auto w = f.worked();
                EXPECT_FALSE(w.delays_full || w.clocks_full || w.arrivals_full || w.slacks_full);
                EXPECT_GT(w.delays, 0u);
                EXPECT_LT(w.delays, 80u);
                EXPECT_LT(w.arrivals, 80u);
            };
            check();
            ASSERT_TRUE(*f.session.write().undo());
            check();
            ASSERT_TRUE(*f.session.write().redo());
            check();
        };
        edit("buffer", [&](auto &view) { f.buffer(view, "b1", "a5_2", {{"g5_2", "A"}}); });
        edit("reconnect", [&](auto &view) { f.connect(view, "g7_3", "B", "a8_2"); });
        edit("another buffer", [&](auto &view) { f.buffer(view, "b2", "a9_4", {{"g9_4", "A"}}); });
        edit("taken out",
             [&](le::ext::WriteView &view)
             {
                 f.connect(view, "g9_4", "A", "a9_4");
                 ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "b2")));
             });
        edit("a register's data", [&](auto &view) { f.connect(view, "e11", "D", "a12_4"); });
        edit("a gate deleted", [&](auto &view) { f.take_out(view, {{"g14_2", "a14_3"}}); });
        edit("gates deleted with their nets", [&](auto &view) { f.take_out(view, {{"g16_2", "a16_3"}, {"g16_3", "a16_4"}, {"g17_4", "a17_5"}}, true, true); });
        edit("a gate made again",
             [&](le::ext::WriteView &view)
             {
                 f.take_out(view, {{"g20_2", "a20_3"}});
                 f.add(view, "g20_2", "NOR2_X1", {{"A", "a20_2"}, {"B", "e"}, {"Z", "a20_3"}});
             });
    }
}

// Cells deleted many at a time: first only what comes after them is worked out again,
// and once too many numbers stand for nothing all is linked again.
TEST(Incremental, DeletesMany)
{
    Edited f("many", rows("many", 300, "DFF_X1", "CK", true), sizes());
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    f.same_as_new();
    const auto netlist = [&] { return *f.engine->netlist(f.session.read()); };
    const auto first = netlist();
    const auto half = [&](int gate)
    {
        std::vector<std::pair<std::string, std::string>> out;
        for (int i = 0; i < 300; i += 2)
            out.emplace_back(std::format("g{}_{}", i, gate), std::format("a{}_{}", i, gate + 1));
        return out;
    };
    for (int gate = 1; gate < 5; ++gate)
    {
        SCOPED_TRACE(gate);
        {
            le::ext::WriteView view = f.session.write("many");
            f.take_out(view, half(gate), true, gate % 2);
        }
        f.same_as_new();
        EXPECT_TRUE(netlist()->same_link(*first));
        EXPECT_FALSE(f.worked().delays_full || f.worked().clocks_full || f.worked().arrivals_full || f.worked().slacks_full);
        EXPECT_EQ(netlist()->stats().instances, 2104u - 150u * static_cast<unsigned>(gate));
    }
    for (int i = 0; i < 4; ++i)
    {
        ASSERT_TRUE(*f.session.write().undo());
        f.same_as_new();
        EXPECT_TRUE(netlist()->same_link(*first));
    }
    EXPECT_EQ(netlist()->live_instances(), netlist()->instances().size());
    {
        le::ext::WriteView view = f.session.write("more");
        for (int gate = 4; gate >= 0; --gate)
            for (int i = 0; i < 300; ++i)
                ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, std::format("g{}_{}", i, gate))));
    }
    f.same_as_new();
    EXPECT_FALSE(netlist()->same_link(*first));
    EXPECT_EQ(netlist()->live_instances(), netlist()->instances().size());
    const auto again = netlist();
    ASSERT_TRUE(*f.session.write().undo());
    f.same_as_new();
    EXPECT_EQ(netlist()->live_instances(), first->instances().size());
}

// What is set on a cell or its net goes with it, comes back with it, and doesn't
// count for another of its name.
TEST(Incremental, SettingsOnWhatIsDeleted)
{
    Edited f("gone", rows("gone", 4), sizes());
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    f.option("shared_clock_credit_below", "9");
    const auto slacks = [&]
    {
        f.same_as_new();
        std::vector<double> out;
        const le::ext::ReadView view = f.session.read();
        if (const auto s = f.engine->slacks(view, f.scenario))
            for (const EndpointSlack &e : (*s)->endpoints())
                out.push_back(e.slack);
        return out;
    };
    const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
    const auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    const std::pair<const char *, std::function<void()>> settings[] = {
        {"nothing", [] {}},
        {"derate", sdc("set_timing_derate -late 1.4 [get_cells g1_2]")},
        {"false path", sdc("set_false_path -through [get_pins g1_2/Z]")},
        {"multicycle", sdc("set_multicycle_path 2 -through [get_cells g1_2]")},
        {"disabled", sdc("set_disable_timing [get_cells g1_2]")},
        {"constant", sdc("set_case_analysis 1 [get_pins g1_2/B]")},
        {"load", sdc("set_load 0.03 [get_nets a1_3]")},
        {"ideal", sdc("set_ideal_network [get_nets a1_3]")},
        {"data check", sdc("set_data_check 0.1 -from [get_pins g2_3/A] -to [get_pins g1_2/A]")},
        {"maximum transition", sdc("set_max_transition 0.01 [get_pins g1_2/Z]")},
        {"RC", [&] { f.wire("a1_3", 700, 12 * ff); }},
        {"RC before it", [&] { f.wire("a1_2", 700, 12 * ff); }},
        {"override",
         [&]
         {
             ASSERT_TRUE(f.session.write("override").create_sta_delay_override(
                 {.scenario = f.scenario, .kind = le::StaArcKind::CELL, .from = pin("g1_2/A"), .to = pin("g1_2/Z"), .value = 0.2 * ns}));
         }},
        {"overridden transition", [&] { ASSERT_TRUE(f.session.write("override").create_sta_transition_override({.scenario = f.scenario, .pin = pin("g1_2/Z"), .value = 0.3 * ns})); }},
        {"a clock on it", sdc("create_clock -name odd -period 0.7 [get_pins g1_2/Z]")},
        {"a generated clock from it", sdc("create_generated_clock -name odd -source [get_pins g1_2/Z] -master_clock clk -divide_by 2 [get_pins g1_3/Z]")},
    };
    const auto plain = slacks();
    ASSERT_FALSE(plain.empty());
    for (const auto &[what, set] : settings)
        for (const bool net : {false, true})
        {
            SCOPED_TRACE(std::format("{}{}", what, net ? ", its net too" : ""));
            set();
            const auto before = slacks();
            {
                le::ext::WriteView view = f.session.write("delete");
                f.take_out(view, {{"g1_2", "a1_3"}}, net, net);
            }
            const auto without = slacks();
            EXPECT_EQ(without == before, std::string_view(what) == "disabled" && !net);
            ASSERT_TRUE(*f.session.write().undo());
            EXPECT_TRUE(slacks() == before);
            ASSERT_TRUE(*f.session.write().redo());
            EXPECT_TRUE(slacks() == without);
            {
                le::ext::WriteView view = f.session.write("again");
                if (net)
                    ASSERT_TRUE(view.create_net({.schematic = f.schematic, .name = "a1_3"}));
                f.add(view, "g1_2", "NAND2_X1", {{"A", "a1_2"}, {"B", "e"}, {"Z", "a1_3"}});
                f.connect(view, "g1_3", "A", "a1_3");
            }
            slacks();
            ASSERT_TRUE(*f.session.write().undo());
            EXPECT_TRUE(slacks() == without);
            ASSERT_TRUE(*f.session.write().undo());
            EXPECT_TRUE(slacks() == before);
            if (std::string_view(what) != "nothing")
                ASSERT_TRUE(*f.session.write().undo());
            EXPECT_TRUE(slacks() == plain);
            if (HasFailure())
                return;
        }
}

// A clock's period changed by the SDC command or on its object works the same out;
// and undo gives back what was there, bit for bit.
TEST(Incremental, AClockChangedEitherWay)
{
    Edited f("either_way", rows("either_way", 12));
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    f.same_as_new();
    const auto now = [&]
    {
        const le::ext::ReadView view = f.session.read();
        return *f.engine->slacks(view, f.scenario);
    };
    const auto before = now();
    const auto period = [&]
    {
        const le::ext::ReadView view = f.session.read();
        const le::Root &root = view.root();
        return root.get_sta_clock(root.get_sta_mode_clocks(f.mode).front())->period;
    };
    double wanted = 0;
    std::vector<sta::Engine::Worked> worked;
    std::vector<std::shared_ptr<const Slacks>> results;
    for (const bool command : {true, false})
    {
        SCOPED_TRACE(command);
        if (command)
        {
            f.sdc({"create_clock -name clk -period 0.9 [get_ports clk]"});
            wanted = period();
        }
        else
        {
            le::ext::WriteView view = f.session.write("period");
            const auto clock = view.root().get_sta_mode_clocks(f.mode).front();
            ASSERT_TRUE(view.update_sta_clock(clock, {.period = wanted}));
        }
        f.same_as_new();
        results.push_back(now());
        worked.push_back(f.worked());
        ASSERT_TRUE(*f.session.write().undo());
        f.same_as_new();
        f.same(*now(), *before);
    }
    f.same(*results[0], *results[1]);
    const auto &a = worked[0], &b = worked[1];
    EXPECT_TRUE(a.delays_full == b.delays_full && a.clocks_full == b.clocks_full && a.arrivals_full == b.arrivals_full && a.slacks_full == b.slacks_full);
    EXPECT_TRUE(a.delays == b.delays && a.arrivals == b.arrivals && a.required == b.required);
    EXPECT_EQ(a.delays, 0u) << "a period moves no delay";
}

// After a file is read anything may have changed: all is linked and timed again.
TEST(Incremental, AFileReadIsWorkedOutInFull)
{
    Edited f("file_read", rows("file_read", 12));
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    f.same_as_new();
    const auto netlist = [&]
    {
        const le::ext::ReadView view = f.session.read();
        return *f.engine->netlist(view);
    };
    const auto before = netlist();
    const std::string file = (std::filesystem::temp_directory_path() / std::format("sta_file_read_{}.v", getpid())).string();
    std::ofstream(file) << "module other (a, z);\n  input a;\n  output z;\n  assign z = a;\nendmodule\n";
    {
        le::ext::WriteView view = f.session.write("read");
        const std::vector<std::string> files{file};
        ASSERT_TRUE(view.read_verilog(files, true, "elsewhere"));
    }
    std::filesystem::remove(file);
    f.same_as_new();
    EXPECT_NE(netlist(), before);
    EXPECT_TRUE(f.worked().delays_full && f.worked().slacks_full);
}

// What is set by library cell goes by the cells the instances have now.
TEST(Incremental, LibraryCellSettingsFollowAResize)
{
    Edited f("by_cell", rows("by_cell", 4), sizes());
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    f.same_as_new();
    const auto worst = [&]
    {
        std::vector<double> out;
        for (const EndpointSlack &e : f.slacks().endpoints())
            out.push_back(e.slack);
        return out;
    };
    for (const char *command : {"set_timing_derate -late 1.5 [get_lib_cells strong/NAND2_X4]", "set_disable_timing [get_lib_cells strong/NAND2_X4]",
                                "set_disable_timing [get_lib_pins strong/NAND2_X4/A]", "set_timing_derate -late -cell_check 1.5 [get_lib_cells strong/DFF_X4]"})
    {
        SCOPED_TRACE(command);
        const char *const name = std::string_view(command).contains("DFF") ? "e1" : "g1_2";
        const char *const cell = std::string_view(command).contains("DFF") ? "DFF_X4" : "NAND2_X4";
        f.swap(name, cell);
        const auto plain = worst();
        ASSERT_TRUE(*f.session.write().undo());
        f.sdc({command});
        f.same_as_new();
        f.swap(name, cell);
        f.same_as_new();
        EXPECT_FALSE(worst() == plain) << "the setting counts for the new cell";
        ASSERT_TRUE(*f.session.write().undo());
        f.same_as_new();
        ASSERT_TRUE(*f.session.write().undo());
        f.same_as_new();
    }
}

// Corners with libraries of their own: cells and arcs by name in each, and one
// that lacks the new cell or some of its arcs.
TEST(Incremental, AResizeInCornersWithOtherLibraries)
{
    // In `slow`, the same names; NAND2_X4 has no arc from B and its pins and arcs
    // come in another order, and there is no DFF_X4.
    std::string slow = sized_library("slow", "X4", 1.4, 30);
    slow.erase(slow.rfind('}'));
    const auto cut = [&](const std::string &cell)
    {
        const std::size_t at = slow.find("  cell (" + cell + ")"), end = std::min(slow.find("  cell (", at + 8), slow.size());
        std::string out = slow.substr(at, end - at);
        slow.erase(at, end - at);
        return out;
    };
    cut("DFF_X4");
    std::string nand = cut("NAND2_X4");
    const std::size_t from_b = nand.find("timing () {\n        related_pin : \"B\"");
    ASSERT_NE(from_b, std::string::npos);
    nand.replace(nand.find("\"B\"", from_b), 3, "\"A\"");
    slow += nand;
    std::string base = sized_library("slow_x1", "X1", 1.4, 30);
    Edited f("corners", rows("corners", 6), {sized_library("strong", "X4", 0.6), slow + "}\n", base});
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    const le::StaScenarioId first = f.scenario;
    le::StaScenarioId second;
    {
        le::ext::WriteView view = f.session.write("scenario");
        auto data = sta::model::default_corner("slow");
        data.library_names = {"slow", "slow_x1"};
        const auto corner = view.create_sta_corner(data);
        ASSERT_TRUE(corner);
        second = view.create_sta_scenario(sta::model::default_scenario("second", f.mode, *corner)).value();
        data = sta::model::default_corner("fast");
        data.library_names = {"sta_tt_0p9v", "strong"};
        ASSERT_TRUE(view.update_sta_scenario(first, {.corner = view.create_sta_corner(data).value()}));
    }
    const std::pair<const char *, const char *> swaps[] = {{"g1_2", "NAND2_X4"}, {"c1", "CKBUF_X4"}, {"g2_2", "NAND2_X4"}, {"g1_2", "NAND2_X1"}, {"s3", "DFF_X4"}, {"o0", "BUF_X4"},
                                                          {"s3", "DFF_X1"},  {"e4", "DFF_X4"},   {"g3_3", "NAND2_X4"}, {"c1", "CKBUF_X1"}, {"g2_2", "NAND2_X1"}, {"e4", "DFF_X1"}};
    for (int round = 0; round < 2; ++round)
        for (const auto &[name, cell] : swaps)
        {
            SCOPED_TRACE(std::format("{} {}", name, cell));
            f.swap(name, cell);
            // One scenario at a time in the second round, so that the other falls behind.
            for (const le::StaScenarioId s : {first, second})
            {
                f.scenario = s;
                if (round == 0 || (std::string_view(name) == "g1_2") == (s == second))
                    f.same_as_new();
            }
            if (HasFailure())
                return;
        }
    EXPECT_GT(f.reported("STA-GRF-003"), 0u) << "DFF_X4 isn't in slow";
}

// A result read before a resize says what it said then, and a report names the
// cells of its own time.
TEST(Incremental, ReportsNameTheCellsOfTheirTime)
{
    Edited f("names", rows("names", 3), sizes());
    constrain_rows(f);
    f.slacks();
    const auto old = f.timed;
    f.swap("g0_2", "NAND2_X4");
    f.slacks();
    const Index g = f.netlist->find_instance("g0_2");
    EXPECT_EQ(old->inputs().binding[late]->leaves->leaves[g].cell->name, "NAND2_X1");
    EXPECT_EQ(f.timed->inputs().binding[late]->leaves->leaves[g].cell->name, "NAND2_X4");
    EXPECT_FALSE(f.worked().slacks_full);
    le::ext::ReadView view = f.session.read();
    sta::Engine fresh(f.ctx.other("liberty").value());
    const std::vector<std::string> args{"-to", "e0/D"};
    const auto report = sta::report::report_paths(*f.engine, view, args, "today"), again = sta::report::report_paths(fresh, view, args, "today");
    ASSERT_TRUE(report && again);
    EXPECT_EQ(*report, *again);
    EXPECT_TRUE(report->contains("NAND2_X4")) << *report;
}

// inc_full_threshold is the part of the graph above which a step is run in full.
TEST(Incremental, RunsInFullAboveTheThreshold)
{
    Edited f("limit", rows("limit", 20));
    constrain_rows(f);
    f.slacks();
    // e goes to every gate.
    f.option("inc_full_threshold", "0.05");
    f.slacks();
    f.sdc({"set_input_transition 0.2 [get_ports e]"});
    f.same_as_new();
    EXPECT_TRUE(f.worked().delays_full);
    f.option("inc_full_threshold", "1");
    f.slacks();
    f.sdc({"set_input_transition 0.3 [get_ports e]"});
    f.same_as_new();
    EXPECT_FALSE(f.worked().delays_full);
    f.option("inc_full_threshold", "0");
    f.slacks();
    f.wire("a3_3", 100, 5 * ff);
    f.same_as_new();
    EXPECT_TRUE(f.worked().delays_full);
}

// Latches that pass data on: their loops are solved again.
TEST(Incremental, LatchesThatPassDataOn)
{
    Edited f("latches", rows("latches", 6, "LATCH_X1", "G"));
    constrain_rows(f, 0.4);
    f.option("inc_full_threshold", "1");
    f.same_as_new();
    for (int i = 0; i < 12; ++i)
    {
        SCOPED_TRACE(i);
        f.wire(std::format("a{}_{}", i % 6, i % 5), 300 + 100 * i, (5 + i) * ff);
        f.same_as_new();
        EXPECT_FALSE(f.worked().delays_full);
    }
}

// An update that fails leaves nothing behind: what is read after the cause is
// gone is right.
TEST(Incremental, RecoversFromAnError)
{
    Edited f("errors", rows("errors", 4));
    constrain_rows(f);
    f.same_as_new();
    // RC that reaches no load.
    {
        le::ext::WriteView view = f.session.write("broken");
        le::ext::ParasiticsBuilder rc;
        const Index net = f.netlist->find_net("a1_1");
        for (const Index pin : f.netlist->nets()[net].pins)
        {
            const std::uint32_t node = rc.add_node();
            rc.add_pin(node, f.netlist->pin_occurrence(pin));
            const std::uint32_t end = rc.add_node();
            rc.add_resistor(node, end, 100);
            rc.add_capacitor(end, 2 * ff);
        }
        ASSERT_TRUE(rc.create(view, f.corner, f.netlist->net_occurrence(net), "mock"));
    }
    {
        const le::ext::ReadView view = f.session.read();
        const auto failed = f.engine->slacks(view, f.scenario);
        ASSERT_FALSE(failed);
        EXPECT_TRUE(failed.error().text.contains("a1_1")) << failed.error().text;
        EXPECT_FALSE(f.engine->slacks(view, f.scenario));
    }
    f.wire("a2_2", 200, 6 * ff);
    ASSERT_TRUE(*f.session.write().undo());
    ASSERT_TRUE(*f.session.write().undo());
    f.same_as_new();
    f.wire("a2_2", 200, 6 * ff);
    f.same_as_new();
}

// Constraints replaced on some of their objects, and increments added there.
TEST(Incremental, PartlyReplacedConstraints)
{
    // Each port and cell is on the only path to an endpoint.
    Edited f("parts", R"(
module parts (clk, d0, d1, d2, y0, y1);
  input clk, d0, d1, d2;
  output y0, y1;
  wire k, div, divn, n1, n2, n3, m1, m2, m3, q1, q2, q3;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  DFF_X1 rd (.D(divn), .CK(k), .Q(div));
  INV_X1 cd (.A(div), .Z(divn));
  BUF_X1 g1 (.A(d0), .Z(n1));
  BUF_X1 g2 (.A(d1), .Z(n2));
  BUF_X1 g3 (.A(d2), .Z(n3));
  INV_X1 h1 (.A(n1), .Z(m1));
  INV_X1 h2 (.A(n2), .Z(m2));
  INV_X1 h3 (.A(n3), .Z(m3));
  DFF_X1 r1 (.D(m1), .CK(k), .Q(q1));
  DFF_X1 r2 (.D(m2), .CK(k), .Q(q2));
  DFF_X1 r3 (.D(m3), .CK(k), .Q(q3));
  BUF_X1 o0 (.A(q1), .Z(y0));
  BUF_X1 o1 (.A(q2), .Z(y1));
endmodule
)");
    constrain(f);
    f.sdc({"set_timing_derate -late -increment 0.02 [get_cells {g1 g2 g3 o0 o1}]", "set_ideal_network -no_propagate [get_ports {d1 d2}]"});
    f.same_as_new();
    ASSERT_FALSE(HasFatalFailure());
    const auto look = [&]
    {
        std::vector<double> out;
        for (const EndpointSlack &e : f.slacks().endpoints())
            out.push_back(e.slack);
        return out;
    };
    std::vector<std::vector<double>> seen{look()};
    for (const char *command : {"set_output_delay 0.4 -clock clk [get_ports y0]", "set_output_delay -max 0.2 -clock clk [get_ports y1]",
                                "set_output_delay 0.3 -clock half -add_delay [get_ports y0]", "set_input_delay 0.3 -clock clk [get_ports d1]",
                                "set_input_delay -min 0.05 -clock clk [get_ports {d0 d1}]", "set_timing_derate -late -increment 0.2 [get_cells {o0 g2}]",
                                "set_timing_derate -late -increment 0.2 [get_cells {o0 g2}]", "set_ideal_network [get_ports d1]"})
    {
        SCOPED_TRACE(command);
        f.sdc({command});
        f.same_as_new();
        ASSERT_FALSE(HasFatalFailure());
        seen.push_back(look());
        EXPECT_NE(seen.back(), seen[seen.size() - 2]);
    }
    for (seen.pop_back(); !seen.empty(); seen.pop_back())
    {
        ASSERT_TRUE(f.session.write().undo());
        f.same_as_new();
        ASSERT_FALSE(HasFatalFailure());
        EXPECT_EQ(look(), seen.back());
    }
}

// Each scenario follows the edits on its own, however long it wasn't asked for.
TEST(Incremental, TwoScenarios)
{
    Edited f("scenarios", rows("scenarios", 6));
    constrain_rows(f);
    f.option("inc_full_threshold", "1");
    const le::StaScenarioId first = f.scenario;
    le::StaScenarioId second;
    {
        le::ext::WriteView view = f.session.write("scenario");
        const auto corner = view.create_sta_corner(sta::model::default_corner("other"));
        ASSERT_TRUE(corner);
        const auto made = view.create_sta_scenario(sta::model::default_scenario("second", f.mode, *corner));
        ASSERT_TRUE(made);
        second = *made;
    }
    for (int i = 0; i < 24; ++i)
    {
        SCOPED_TRACE(i);
        f.wire(std::format("a{}_{}", i % 6, i % 5), 100 + 50 * i, (3 + i) * ff);
        if (i % 4 == 0)
            f.sdc({std::format("set_output_delay {} -clock clk [get_ports y0]", 0.01 * i).c_str()});
        f.scenario = i % 5 == 4 ? second : first;
        f.same_as_new();
        EXPECT_FALSE(i > 4 && f.worked().delays_full);
        if (HasFatalFailure())
            return;
    }
}

// Saved after edits it was brought up to date with, and read into a new session:
// the same slack.
TEST(Incremental, SavedAfterEditsAndReopened)
{
    Edited f("reread", rows("reread", 4));
    constrain_rows(f);
    f.slacks();
    // (Parasitics are never saved.)
    f.sdc({"set_load 0.01 [get_nets a1_1]"});
    f.slacks();
    f.sdc({"set_output_delay 0.3 -clock clk [get_ports y1]"});
    // By name: the new session numbers its pins its own way.
    const auto look = [](const Slacks &s)
    {
        const auto &graph = s.arrivals().graph();
        std::map<std::tuple<std::string, int, int>, double> out;
        for (const EndpointSlack &e : s.endpoints())
            out[{graph.netlist().pin_name(graph.vertices()[e.endpoint].pin), e.mm, e.group}] = e.slack;
        return out;
    };
    const auto before = look(f.slacks());
    EXPECT_FALSE(f.worked().slacks_full);
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_incremental_{}.led", getpid());
    ASSERT_TRUE(f.session.write().write_db(path.string()));

    le::Session reopened;
    le::StaScenarioId scenario;
    {
        le::ext::WriteView view = reopened.write("reopen");
        const auto read = view.read_db(path.string());
        std::filesystem::remove(path);
        ASSERT_TRUE(read) << read.error();
        const std::vector<std::string> libs{(liberty_data_dir / "sta_tt_0p9v_nldm.lib").string()};
        ASSERT_TRUE(liberty::load_libraries(view, liberty::build_files(libs), libs));
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_reread"), "reread"))));
        scenario = (*sta::model::ensure_scenarios(view)).front();
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    le::ext::ReadView view = reopened.read();
    const auto after = sta::engine(ctx)->slacks(view, scenario);
    ASSERT_TRUE(after) << after.error().text;
    const auto now = look(**after);
    EXPECT_EQ(now.size(), before.size());
    for (const auto &[key, slack] : before)
    {
        ASSERT_TRUE(now.contains(key)) << std::get<0>(key);
        EXPECT_EQ(now.at(key), slack) << std::get<0>(key) << " " << std::get<1>(key);
    }
}

// Two threads that read after each edit get the same numbers.
TEST(Incremental, ReadByThreads)
{
    Edited f("threads", rows("threads", 12));
    constrain_rows(f);
    for (int i = 0; i < 20; ++i)
    {
        f.wire(std::format("a{}_{}", i % 12, i % 5), 100 + 50 * i, (3 + i) * ff);
        if (i % 2)
        {
            const std::string net = std::format("a{}_5", i % 12);
            const auto loads = f.loads(net);
            {
                le::ext::WriteView view = f.session.write("buffer");
                f.buffer(view, std::format("b{}", i), net, loads);
            }
            f.relink();
        }
        std::shared_ptr<const Slacks> got[4];
        {
            std::vector<std::jthread> threads;
            for (auto &out : got)
                threads.emplace_back(
                    [&]
                    {
                        const le::ext::ReadView view = f.session.read();
                        if (auto result = f.engine->slacks(view, f.scenario))
                            out = *result;
                    });
        }
        for (const auto &s : got)
        {
            ASSERT_TRUE(s);
            f.same(*s, *got[0]);
        }
        f.same_as_new();
        if (HasFailure())
            return;
    }
}

// The options that need two neighbours on a net, or a neighbour whose own arrival
// crosstalk moves: a read after a change, its undo and its redo.
TEST(Incremental, FollowsCrosstalkOptions)
{
    Edited f("noise_options", rows("noise_options", 6));
    constrain_rows(f);
    f.option("crosstalk", "1");
    for (int i = 0; i < 6; ++i)
        for (int l = 0; l < 6; ++l)
            f.wire(std::format("a{}_{}", i, l), 300, 4 * ff, i ? 3 * ff : 0, std::format("a{}_{}", i - 1, (l + 1) % 6));
    const auto see = [&]
    {
        f.same_as_new();
        std::vector<double> out;
        for (const EndpointSlack &e : f.slacks().endpoints())
            out.push_back(e.slack);
        f.timed = nullptr;
        return out;
    };
    const std::vector<double> base = see();
    EXPECT_EQ(f.worked().passes, 2);
    for (const auto &[name, value] : {std::pair("crosstalk_passes", "1"), std::pair("crosstalk_min_share", "0.4")})
    {
        SCOPED_TRACE(name);
        f.option(name, value);
        const std::vector<double> changed = see();
        EXPECT_NE(changed, base);
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_EQ(see(), base);
        ASSERT_TRUE(*f.session.write().redo());
        EXPECT_EQ(see(), changed);
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_EQ(see(), base);
    }
}

// Crosstalk read by several threads at once, and worked out by any number of them.
TEST(Incremental, CrosstalkByThreads)
{
    Edited f("noisy_threads", rows("noisy_threads", 12));
    constrain_rows(f);
    f.option("crosstalk", "1");
    for (int i = 0; i < 48; ++i)
        f.wire(std::format("a{}_{}", i % 12, i / 12), 300, 4 * ff, 3 * ff, std::format("a{}_{}", (i + 1) % 12, i / 12));
    for (int i = 0; i < 6; ++i)
    {
        f.wire(std::format("a{}_{}", i % 12, i % 4), 100 + 50 * i, (3 + i) * ff, 2 * ff, std::format("a{}_{}", (i + 5) % 12, i % 4));
        if (i % 2)
        {
            le::ext::WriteView view = f.session.write("connect");
            f.connect(view, std::format("e{}", i), "D", std::format("a{}_5", i + 1));
        }
        std::shared_ptr<const Slacks> got[4];
        {
            std::vector<std::jthread> threads;
            for (auto &out : got)
                threads.emplace_back(
                    [&]
                    {
                        const le::ext::ReadView view = f.session.read();
                        if (auto result = f.engine->slacks(view, f.scenario))
                            out = *result;
                    });
        }
        for (const auto &s : got)
        {
            ASSERT_TRUE(s);
            f.same(*s, *got[0]);
        }
        f.same_as_new();
        if (HasFailure())
            return;
    }
    const le::ext::ReadView view = f.session.read();
    const auto arrivals = (*f.engine->slacks(view, f.scenario))->arrivals_ptr();
    const auto rc = *f.engine->parasitics(view);
    const sta::si::Exclusions none;
    const sta::si::CrosstalkCalculator calculator(view.root(), arrivals, *rc, none, {});
    const std::size_t nets = f.netlist->nets().size();
    const auto one = *sta::si::Crosstalk::run(calculator, nets, nullptr);
    EXPECT_GT(one->deltas()->size(), 40u);
    for (int threads : {1, 4})
    {
        sta::util::Executor executor(threads);
        const auto other = *sta::si::Crosstalk::run(calculator, nets, &executor);
        ASSERT_EQ(other->deltas()->size(), one->deltas()->size());
        for (std::size_t i = 0; i < one->deltas()->size(); ++i)
        {
            const auto &a = (*one->deltas())[i], &b = (*other->deltas())[i];
            EXPECT_TRUE(a.edge == b.edge && same_bits(a.delay, b.delay) && same_bits(a.slew, b.slew)) << a.edge;
        }
    }
}

namespace
{
    // The slack near a cell, as it is and with another cell.
    sta::Result<sta::ResizeEstimate> estimate(Edited &f, const std::string &pin, const std::string &cell)
    {
        sta::Timing timing = sta::Timing::of(f.session.handle());
        const auto results = timing.update();
        EXPECT_TRUE(results) << (results ? "" : results.error().text);
        const le::ext::ReadView view = f.session.read();
        return timing.estimate_resize(*results, view, *results->pin(pin), cell, f.scenario);
    }
}

// Where every path ends near the cell, an estimate is what the resize then gives.
TEST(ResizeEstimate, ExactNearEndpoints)
{
    const std::string text = "module near (clk, a, b, y);\n  input clk, a, b;\n  output y;\n  wire n1, q1, n2, q3;\n"
                             "  BUF_X1 g1 (.A(a), .Z(n1));\n  DFF_X1 e2 (.D(a), .CK(clk));\n  DFF_X1 e1 (.D(n1), .CK(clk), .Q(q1));\n"
                             "  DFF_X1 e3 (.D(q1), .CK(clk), .Q(q3));\n  BUF_X1 g3 (.A(q3), .Z(y));\n"
                             "  INV_X1 g2 (.A(b), .Z(n2));\n  DFF_X1 e4 (.D(n2), .CK(clk));\n  DFF_X1 e5 (.D(n2), .CK(clk));\nendmodule\n";
    struct Setting
    {
        const char *what;
        std::function<void(Edited &)> make;
        bool currents = false;
    };
    const Setting settings[] = {
        {"pins only", [](Edited &) {}},
        {"RC", [](Edited &f) { for (const char *net : {"a", "n1", "q1", "n2", "q3", "y"}) f.wire(net, 400, 6 * ff); }},
        {"one pole wires", [](Edited &f) { f.wire("a", 400, 6 * ff); f.wire("n1", 900, 9 * ff); f.option("wire_delay_model", "elmore"); }},
        {"lumped", [](Edited &f) { f.wire("a", 0, 6 * ff); f.wire("n1", 0, 6 * ff); }},
        {"a driving cell", [](Edited &f) { f.wire("a", 300, 4 * ff); f.sdc({"set_driving_cell -lib_cell BUF_X1 [get_ports a]"}); }},
        {"a driving resistance", [](Edited &f) { f.wire("a", 300, 4 * ff); f.sdc({"set_drive 2 [get_ports a]"}); }},
        {"a load given", [](Edited &f) { f.wire("n1", 300, 4 * ff); f.sdc({"set_load 0.02 [get_nets n1]", "set_load 0.03 -subtract_pin_load [get_nets q1]"}); }},
        {"an ideal net", [](Edited &f) { f.sdc({"set_ideal_network -no_propagate [get_nets a]", "set_ideal_transition 0.03 [get_ports a]"}); }},
        {"derates", [](Edited &f) { f.sdc({"set_timing_derate -late 1.1", "set_timing_derate -early 0.9", "set_timing_derate -late -cell_check 1.2"}); }},
        {"a delay for the path", [](Edited &f) { f.sdc({"set_max_delay 0.2 -to [get_pins e1/D]", "set_multicycle_path 2 -setup -from [get_pins e1/CK]"}); }},
        {"currents, pins only", [](Edited &) {}, true},
        {"currents, RC", [](Edited &f) { for (const char *net : {"a", "n1", "q1", "n2", "q3", "y"}) f.wire(net, 400, 6 * ff); }, true},
        {"currents, a driving cell", [](Edited &f) { f.wire("a", 300, 4 * ff); f.sdc({"set_driving_cell -lib_cell BUF_X1 [get_ports a]"}); }, true},
    };
    int moved = 0;
    for (const Setting &setting : settings)
        for (const auto &[pin, kind] : std::initializer_list<std::pair<const char *, std::string>>{{"g1/A", "BUF"}, {"e1/D", "DFF"}, {"g2/Z", "INV"}, {"g3/A", "BUF"}})
            for (const char *size : {"_X4", "_X3"})
            {
                SCOPED_TRACE(std::string(setting.what) + ", " + pin + " to " + size);
                Edited f("near", text, sizes(setting.currents));
                if (setting.currents)
                    f.option("delay_calc_model", "ccs");
                f.sdc({"create_clock -name clk -period 0.6 [get_ports clk]", "set_clock_transition 0.03 clk", "set_input_delay 0.1 -clock clk [get_ports {a b}]",
                       "set_input_transition 0.05 [get_ports {a b}]", "set_output_delay 0.1 -clock clk [get_ports y]"});
                setting.make(f);
                const auto as_is = estimate(f, pin, kind + "_X1"), guess = estimate(f, pin, kind + size);
                ASSERT_TRUE(as_is && guess) << (guess ? "" : guess.error().text);
                // The cell it has changes nothing.
                EXPECT_EQ(as_is->setup.now, as_is->setup.resized);
                EXPECT_EQ(as_is->hold.now, as_is->hold.resized);
                EXPECT_EQ(as_is->setup.now, guess->setup.now);
                EXPECT_EQ(as_is->hold.now, guess->hold.now);
                f.swap(std::string(pin).substr(0, 2), kind + size);
                const auto real = estimate(f, pin, kind + size);
                ASSERT_TRUE(real);
                for (const auto part : {&sta::ResizeEstimate::setup, &sta::ResizeEstimate::hold})
                {
                    ASSERT_TRUE(((*guess).*part).resized && ((*real).*part).now);
                    EXPECT_NEAR(*((*guess).*part).resized, *((*real).*part).now, 1e-17);
                    moved += *((*guess).*part).resized != *((*guess).*part).now;
                }
            }
    EXPECT_GT(moved, 100);
}

// In random designs: exactly nothing for the cell there is, and close to the resize for another.
TEST(ResizeEstimate, CloseToTheResize)
{
    double off = 0, change = 0;
    int estimates = 0, wrong_way = 0;
    for (const unsigned seed : {1u, 2u, 3u})
        for (const char *option : {"", "crosstalk", "statistical_timing", "lvf_moments", "currents"})
        {
            std::mt19937 random(seed);
            const int gates = 60, flops = 10;
            const bool currents = std::string_view(option) == "currents", moments = std::string_view(option) == "lvf_moments";
            Edited f("guess", random_design("guess", random, gates, flops, seed == 3), moments ? varied_sizes() : sizes(currents));
            constrain(f);
            for (int i = 0; i < gates; i += 2)
                f.wire(std::format("n{}", i), 200, 3 * ff, i % 6 ? 0 : 2 * ff, std::format("n{}", i + 2));
            if (currents)
                f.option("delay_calc_model", "ccs");
            else if (*option)
                f.option(moments ? "statistical_timing" : option, "1");
            if (moments || std::string_view(option) == "statistical_timing")
                f.vary(0.08);
            const auto cell_of = [&](const std::string &name)
            {
                const auto &leaf = f.netlist->instances()[f.netlist->find_instance(name)];
                return leaf.shape->name;
            };
            for (int i = 0; i < gates; i += 7)
            {
                const std::string name = std::format("g{}", i), own = cell_of(name), pin = name + "/A", other = own.substr(0, own.find('_')) + "_X4";
                SCOPED_TRACE(std::format("seed {} {} {} {}", seed, option, name, own));
                const auto as_is = estimate(f, pin, own), guess = estimate(f, pin, other);
                ASSERT_TRUE(as_is && guess) << (guess ? "" : guess.error().text);
                EXPECT_EQ(as_is->setup.now, as_is->setup.resized);
                EXPECT_EQ(as_is->hold.now, as_is->hold.resized);
                f.swap(name, other);
                const auto real = estimate(f, pin, other);
                ASSERT_TRUE(real);
                f.swap(name, own);
                if (!guess->setup.now)
                    continue;
                const double expected = *real->setup.now - *guess->setup.now, got = *guess->setup.resized - *guess->setup.now;
                ++estimates;
                off += std::abs(expected - got);
                change += std::abs(expected);
                wrong_way += expected * got < 0 && std::abs(expected) > 1e-12;
            }
        }
    EXPECT_GT(estimates, 50);
    std::cout << estimates << " estimates, " << 100 * off / change << " % off, " << wrong_way << " the wrong way\n";
    EXPECT_LT(off, 0.2 * change);
    EXPECT_LE(wrong_way, estimates / 20);
}

TEST(ResizeEstimate, Refused)
{
    Edited f("refused", rows("refused", 2), sizes());
    constrain_rows(f);
    sta::Timing timing = sta::Timing::of(f.session.handle());
    const auto results = timing.update();
    ASSERT_TRUE(results);
    const auto ask = [&](sta::Pin pin, const char *cell, std::optional<le::StaScenarioId> scenario = {})
    {
        const le::ext::ReadView view = f.session.read();
        const auto got = timing.estimate_resize(*results, view, pin, cell, scenario.value_or(f.scenario));
        return got ? std::string() : got.error().id + " " + got.error().text;
    };
    const sta::Pin gate = *results->pin("g1_0/A");
    EXPECT_EQ(ask(gate, "NAND2_X4"), "");
    EXPECT_EQ(ask(gate, "NAND2_X9"), "STA-API-008 the scenario's libraries have no cell NAND2_X9");
    EXPECT_NE(ask(gate, "BUF_X4").find("BUF_X4 can't take the place of g1_0 (NAND2_X1)"), std::string::npos) << ask(gate, "BUF_X4");
    EXPECT_NE(ask(*results->pin("clk"), "BUF_X4").find("clk isn't a cell's pin"), std::string::npos);
    EXPECT_NE(ask({static_cast<std::uint32_t>(results->pin_count())}, "BUF_X4").find("STA-API-008"), std::string::npos);
    EXPECT_NE(ask(gate, "NAND2_X4", le::StaScenarioId{}).find("STA-API-007"), std::string::npos);
    f.swap("g1_0", "NAND2_X4");
    EXPECT_EQ(ask(gate, "NAND2_X1"), "STA-API-007 the timing results are out of date");

    // A clock's buffer.
    std::mt19937 random(1);
    Edited g("tree", random_design("tree", random, 20, 6, false), sizes());
    constrain(g);
    const auto refused = estimate(g, "c0/A", "CKBUF_X4");
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().text, "c0 is in a clock's network");
}

// Several threads may ask at once.
TEST(ResizeEstimate, ByThreads)
{
    Edited f("many", rows("many", 8), sizes());
    constrain_rows(f);
    for (int i = 0; i < 8; ++i)
        f.wire(std::format("a{}_2", i), 300, 5 * ff);
    sta::Timing timing = sta::Timing::of(f.session.handle());
    const auto results = timing.update();
    ASSERT_TRUE(results);
    std::vector<std::vector<std::optional<double>>> got(4);
    {
        std::vector<std::jthread> threads;
        for (auto &mine : got)
            threads.emplace_back(
                [&]
                {
                    const le::ext::ReadView view = f.session.read();
                    for (int i = 0; i < 8; ++i)
                        for (int k = 0; k < 4; ++k)
                            if (const auto e = timing.estimate_resize(*results, view, *results->pin(std::format("g{}_{}/A", i, k)), "NAND2_X4", f.scenario))
                                mine.push_back(e->setup.resized);
                });
    }
    EXPECT_EQ(got[0].size(), 32u);
    for (const auto &mine : got)
        EXPECT_EQ(mine, got[0]);
}

// The clock network is kept over an edit to the connections only when no clock gets
// to what the edit changes, nor to anything else that decides where the clocks go.
TEST(Incremental, KeepsClockNetwork)
{
    Edited f("kept_clocks",
             "module kept_clocks (clk, other, d, en, y, z);\n  input clk, other, d, en;\n  output y, z;\n"
             "  wire k0, k1, q, nq, kd, g0, g1, a, b, c, e, h, o, t, low, k2, w;\n"
             "  CKBUF_X1 c0 (.A(clk), .Z(k0));\n"
             "  DFF_X1 div (.D(nq), .CK(k0), .Q(q));\n  INV_X1 i0 (.A(q), .Z(nq));\n  NAND2_X1 b0 (.A(q), .B(nq), .Z(kd));\n" // divides clk by 2
             "  BUF_X1 e0 (.A(en), .Z(g0));\n  BUF_X1 e1 (.A(g0), .Z(g1));\n  NAND2_X1 gate (.A(k0), .B(g1), .Z(k1));\n"
             "  DFF_X1 r0 (.D(d), .CK(k0), .Q(a));\n  BUF_X1 u0 (.A(a), .Z(b));\n  NAND2_X1 u1 (.A(b), .B(e), .Z(c));\n"
             "  DFF_X1 r1 (.D(c), .CK(k1), .Q(y));\n  DFF_X1 r2 (.D(b), .CK(kd), .Q(e));\n"
             "  BUF_X1 t0 (.A(en), .Z(t));\n  TIELO_X1 zero (.Z(low));\n  NAND2_X1 gate2 (.A(k1), .B(t), .Z(k2));\n  DFF_X1 r4 (.D(b), .CK(k2), .Q(w));\n"
             "  DFF_X1 r3 (.D(e), .CK(other), .Q(z));\n"
             "  NAND2_X1 s0 (.A(e), .B(d), .Z(h));\n  BUF_X1 last (.A(a), .Z(o));\nendmodule\n",
             sizes());
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "create_clock -name other -period 3 [get_ports other]",
           "create_generated_clock -name half -source [get_ports clk] -divide_by 2 [get_pins b0/Z]", "set_propagated_clock [get_clocks {clk half}]",
           "create_generated_clock -name odd -source [get_pins last/Z] -master_clock clk -divide_by 2 [get_pins s0/Z]",
           "set_input_delay 0.1 -clock clk [get_ports {d en}]", "set_output_delay 0.1 -clock clk [get_ports {y z}]",
           "set_input_transition 0.05 [get_ports {clk other d en}]"});
    f.same_as_new();
    int made = 0;
    const auto buffer = [&](const char *net, const char *instance, const char *pin)
    {
        le::ext::WriteView view = f.session.write("buffer");
        f.buffer(view, std::format("n{}", ++made), net, {{instance, pin}});
    };
    const auto connect = [&](const char *instance, const char *pin, const char *net)
    {
        le::ext::WriteView view = f.session.write("connect");
        f.connect(view, instance, pin, net);
    };
    // The edit, its undo and its redo.
    const auto check = [&](const char *what, bool kept, const std::function<void()> &edit)
    {
        SCOPED_TRACE(what);
        edit();
        for (int step = 0; step < 3; ++step)
        {
            if (step == 1)
                ASSERT_TRUE(*f.session.write().undo());
            if (step == 2)
                ASSERT_TRUE(*f.session.write().redo());
            f.same_as_new();
            ASSERT_EQ(f.network()->followed(), kept) << step;
        }
    };
    check("a buffer in data", true, [&] { buffer("a", "u0", "A"); });
    check("a reconnected data pin", true, [&] { connect("u1", "B", "a"); });
    const auto take_out = [&](const char *instance, const char *output)
    {
        le::ext::WriteView view = f.session.write("delete");
        f.take_out(view, {{instance, output}}, true);
    };
    check("a data cell taken out", true, [&] { take_out("u0", "b"); });
    ASSERT_TRUE(*f.session.write().undo());
    // The divided clock comes another way, but its source stays on its level.
    const auto before = f.network();
    check("a buffer between the divider's register and the divided clock's source", true, [&] { buffer("q", "b0", "A"); });
    EXPECT_FALSE(f.network()->same_content(*before));
    check("a buffer in the clock", false, [&] { buffer("k0", "r0", "CK"); });
    check("a clock pin on another clock", false, [&] { connect("r3", "CK", "k0"); });
    check("a data pin on a clock", false, [&] { connect("u1", "B", "k0"); });
    // No clock gets to the pin, but the constant there holds a gate.
    check("a constant at a gate", false, [&] { connect("t0", "A", "low"); });
    // It puts the gate, and what comes after it, on other levels.
    check("a buffer in a gate's data", false, [&] { buffer("g0", "e1", "A"); });

    check("a cell of the clock taken out", false, [&] { take_out("c0", "k0"); });
    // It puts the gate on another level.
    check("a cell before a gate taken out", false, [&] { take_out("e1", "g1"); });
    for (int i = 0; i < 2; ++i)
        ASSERT_TRUE(*f.session.write().undo());

    // Which no clock gets to, but which is another clock's -source pin.
    check("a cell taken out", false,
          [&]
          {
              le::ext::WriteView view = f.session.write("delete");
              ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "last")));
          });
    ASSERT_TRUE(*f.session.write().undo());

    // With a constraint changed too, or first.
    const auto with = [&](const char *command)
    {
        SCOPED_TRACE(command);
        f.relink();
        f.sdc({command});
        buffer("b", "u1", "A");
        f.same_as_new();
        EXPECT_FALSE(f.network()->followed());
        f.sdc({command});
        f.same_as_new();
        buffer("b", "r2", "D");
        f.same_as_new();
        EXPECT_TRUE(f.network()->followed());
    };
    with("set_clock_latency 0.3 [get_clocks other]");
    with("set_clock_latency -source 0.2 [get_clocks clk]");
    with("set_clock_transition 0.07 [get_clocks other]");
    with("set_clock_latency 0.1 [get_pins r0/CK]");
    with("set_propagated_clock [get_pins r3/CK]");
    with("set_clock_sense -positive [get_pins gate/Z]");
    with("set_case_analysis 1 [get_pins gate/B]");
    with("set_disable_timing [get_cells c0]");
    with("create_clock -name other -period 4 [get_ports other]");
}

// Time from an edit to the slack, against a full run: STA_BENCH=1 to run it.
// STA_BENCH_STATISTICAL=1: with statistical timing. STA_BENCH_DEPTHS=1: with depth derates.
// STA_BENCH_MOMENTS=1: with statistical timing and LVF moments. STA_BENCH_EXACT_TRANSITIONS=1: without transitions that vary.
static void bench_edits(bool local)
{
    if (!std::getenv("STA_BENCH"))
        GTEST_SKIP() << "a benchmark: set STA_BENCH=1";
    const char *size = std::getenv("STA_BENCH_ROWS");
    const int n = size ? std::atoi(size) : 10000;
    const std::string name = local ? "bench_rows" : "bench_huge_net";
    Edited f(name, rows(name, n, "DFF_X1", "CK", local), std::getenv("STA_BENCH_MOMENTS") ? varied_sizes() : sizes());
    constrain_rows(f, 2);
    if (std::getenv("STA_BENCH_STATISTICAL") || std::getenv("STA_BENCH_MOMENTS"))
        f.vary_all();
    if (std::getenv("STA_BENCH_EXACT_TRANSITIONS"))
        f.option("statistical_transitions", "false");
    if (std::getenv("STA_BENCH_DEPTHS"))
    {
        f.option("aocv_enabled", "1");
        le::ext::WriteView view = f.session.write("depths");
        const le::Root &root = view.root();
        const le::StaCornerId corner = root.get_sta_scenario(f.scenario)->corner;
        const std::vector<double> depths{1, 2, 4, 8}, distances{0, 100}, slow{1.1, 1.12, 1.08, 1.1, 1.06, 1.08, 1.04, 1.06}, fast{0.9, 0.88, 0.92, 0.9, 0.94, 0.92, 0.96, 0.94};
        ASSERT_TRUE(view.create_sta_depth_derate({.corner = corner, .early_late = le::StaEarlyLate::LATE, .depths = depths, .distances = distances, .values = slow}));
        ASSERT_TRUE(view.create_sta_depth_derate({.corner = corner, .early_late = le::StaEarlyLate::EARLY, .depths = depths, .distances = distances, .values = fast}));
        const auto layout = view.create_layout(le::LayoutData{.design = f.top}).value();
        std::mt19937 random(1);
        const auto &listed = root.get_schematic_instances(f.schematic);
        for (const le::InstanceId id : std::vector(listed.begin(), listed.end()))
            ASSERT_TRUE(view.create_placement({.layout = layout, .name = root.get_instance(id)->name, .reference_design = root.get_instance(id)->reference_design, .physical_only = false,
                                               .placement_status = le::PlacementStatus::PLACED, .location = f.anywhere(random)}));
    }
    const auto time = [&](sta::Engine &engine)
    {
        const le::ext::ReadView view = f.session.read();
        const auto start = std::chrono::steady_clock::now();
        EXPECT_TRUE(engine.slacks(view, f.scenario));
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    std::cout << std::format("{} cells: linked and timed in {:.1f} ms\n", 7 * n + 4, time(*f.engine));
    const auto bench = [&](const char *what, const std::function<void(int)> &edit)
    {
        std::vector<double> updates, full;
        for (int i = 0; i < 9; ++i)
        {
            edit(i);
            updates.push_back(time(*f.engine));
            const auto w = f.worked();
            if (i == 0)
                std::cout << std::format("{:24} full: {}{}{}{}, vertices: delays {}, arrivals {}, required {}, refined {}\n", what, int(w.delays_full), int(w.clocks_full),
                                         int(w.arrivals_full), int(w.slacks_full), w.delays, w.arrivals, w.required, w.refined);
            // The same steps in full.
            f.option("inc_full_threshold", "0");
            time(*f.engine);
            edit(i + 100);
            full.push_back(time(*f.engine));
            f.option("inc_full_threshold", "0.3");
            time(*f.engine);
        }
        std::ranges::sort(updates);
        std::ranges::sort(full);
        std::cout << std::format("{:24} update {:8.2f} ms (worst {:.2f}), in full {:8.2f} ms\n", what, updates[4], updates[8], full[4]);
    };
    bench("one data net's RC", [&](int i) { f.wire(std::format("a{}_2", 37 * (i % 100)), 100 + i, (5 + 0.1 * i) * ff); });
    bench("an output delay", [&](int i) { f.sdc({std::format("set_output_delay {} -clock clk [get_ports y0]", 0.1 + 0.001 * i).c_str()}); });
    bench("one cell's derate", [&](int i) { f.sdc({std::format("set_timing_derate -late {} [get_cells g5_2]", 1.1 + 0.001 * i).c_str()}); });
    bench("one gate resized", [&, big = false](int) mutable { f.swap("g9_2", (big = !big) ? "NAND2_X4" : "NAND2_X1"); });
    bench("one register resized", [&, big = false](int) mutable { f.swap("e9", (big = !big) ? "DFF_X4" : "DFF_X1"); });
    {
        sta::Timing timing = sta::Timing::of(f.session.handle());
        const auto results = timing.update();
        ASSERT_TRUE(results);
        const le::ext::ReadView view = f.session.read();
        const int count = local ? 1000 : 5;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < count; ++i)
            EXPECT_TRUE(timing.estimate_resize(*results, view, *results->pin(std::format("g{}_2/A", i)), "NAND2_X4", f.scenario));
        std::cout << std::format("one resize estimated     {:15.4f} ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / count);
    }
    {
        const le::ext::ReadView view = f.session.read();
        const auto filter = [&](const char *what, const char *expression)
        {
            const auto start = std::chrono::steady_clock::now();
            const auto pins = view.get_pins({.filter = expression});
            EXPECT_TRUE(pins);
            std::cout << std::format("{:24} {:8.1f} ms, {} pins\n", what, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), pins ? pins->size() : 0);
        };
        filter("all pins by a field", ".name == A");
        filter("all pins by slack", ".sta_setup_slack < 0.3");
        filter("again", ".sta_setup_slack < 0.3");
        filter("by where paths end", ".sta_ends_paths == 1");
    }
    int made = 0;
    bench("one buffer inserted",
          [&](int i)
          {
              le::ext::WriteView view = f.session.write("buffer");
              const int row = 50 + 13 * (i % 100);
              f.buffer(view, std::format("b{}", ++made), std::format("a{}_3", row), {{std::format("g{}_3", row), "A"}});
          });
    bench("one pin reconnected",
          [&](int i)
          {
              le::ext::WriteView view = f.session.write("reconnect");
              f.connect(view, std::format("g{}_2", 7 * (i % 100)), "B", i < 100 ? std::format("a{}_1", 7 * i + 3) : "e");
          });
    const auto take_out = [&](int gate, int from, int count)
    {
        le::ext::WriteView view = f.session.write("delete");
        std::vector<std::pair<std::string, std::string>> cells;
        for (int i = from; i < from + count; ++i)
            cells.emplace_back(std::format("g{}_{}", i, gate), std::format("a{}_{}", i, gate + 1));
        f.take_out(view, cells, true);
    };
    bench("one gate deleted", [&, row = 400](int) mutable { take_out(1, ++row, 1); });
    bench("a deletion undone",
          [&, row = 500](int) mutable
          {
              take_out(1, ++row, 1);
              time(*f.engine);
              ASSERT_TRUE(*f.session.write().undo());
          });
    bench("1 % of the rows' gates", [&, row = n / 2](int) mutable { take_out(1, row += n / 100, n / 100); });
    bench("half the clock tree", [&](int i) { f.wire("k1", 0, (50 + i) * ff); });
}

// Every net of a few loads but the clock's.
TEST(Incremental, BenchEditToSlack) { bench_edits(true); }

// Nearly every edit is next to a net with loads in every row, which are added up again.
TEST(Incremental, BenchEditToSlackHugeNet) { bench_edits(false); }

// What sta_run adds to the update after an edit, by what it stores.
TEST(Incremental, BenchStoredResults)
{
    if (!std::getenv("STA_BENCH"))
        GTEST_SKIP() << "a benchmark: set STA_BENCH=1";
    const char *size = std::getenv("STA_BENCH_ROWS");
    const int n = size ? std::atoi(size) : 10000;
    Edited f("bench_stored", rows("bench_stored", n, "DFF_X1", "CK", true), sizes());
    constrain_rows(f, 2);
    bool big = false;
    using Args = std::vector<std::string>;
    std::cout << std::format("{} cells\n", 7 * n + 4);
    for (const Args &args : {Args{"-no_paths"}, Args{"-no_paths", "-max_violations", "10000"}, Args{"-max_violations", "0"}, Args{}, Args{"-delay_calculation"}})
    {
        std::vector<double> took;
        for (int i = 0; i < 10; ++i)
        {
            f.swap("g9_2", (big = !big) ? "NAND2_X4" : "NAND2_X1");
            const auto start = std::chrono::steady_clock::now();
            ASSERT_TRUE(sta::results::run(f.ctx, *f.engine, args));
            if (i > 0) // the first links the design
                took.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        std::ranges::sort(took);
        std::string what;
        for (const std::string &a : args)
            what += " " + a;
        std::cout << std::format("sta_run{}: {:.2f} ms (worst {:.2f})\n", what, took[4], took.back());
    }
}

// What crosstalk costs: every net of a row next to the same one of the row before.
TEST(Incremental, BenchCrosstalk)
{
    if (!std::getenv("STA_BENCH"))
        GTEST_SKIP() << "a benchmark: set STA_BENCH=1";
    const char *size = std::getenv("STA_BENCH_ROWS");
    const int n = size ? std::atoi(size) : 3000;
    Edited f("bench_noise", rows("bench_noise", n));
    constrain_rows(f, 2);
    for (int i = 0; i < n; ++i)
        for (int l = 0; l < 6; ++l)
            f.wire(std::format("a{}_{}", i, l), 300, 6 * ff, i ? 4 * ff : 0, std::format("a{}_{}", i - 1, l));
    const auto time = [&]
    {
        const le::ext::ReadView view = f.session.read();
        const auto start = std::chrono::steady_clock::now();
        EXPECT_TRUE(f.engine->slacks(view, f.scenario));
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    // By an engine that has only linked the design and read its RC.
    const char *count = std::getenv("STA_BENCH_THREADS");
    const int threads = count ? std::atoi(count) : 1;
    const auto in_full = [&]
    {
        const le::ext::ReadView view = f.session.read();
        sta::Engine fresh(f.ctx.other("liberty").value());
        fresh.executor().set_concurrency(threads);
        EXPECT_TRUE(fresh.graph(view));
        EXPECT_TRUE(fresh.parasitics(view));
        const auto start = std::chrono::steady_clock::now();
        EXPECT_TRUE(fresh.slacks(view, f.scenario));
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    // Resident memory in MB.
    const auto memory = []
    {
        std::ifstream in("/proc/self/statm");
        long all = 0, resident = 0;
        in >> all >> resident;
        return static_cast<double>(resident * sysconf(_SC_PAGESIZE)) / 1e6;
    };
    const auto edits = [&]
    {
        std::vector<double> out;
        for (int i = 0; i < 9; ++i)
        {
            f.wire(std::format("a{}_2", 37 * (i % 40)), 100 + i, (5 + 0.1 * i) * ff, 4 * ff, std::format("a{}_2", 37 * (i % 40) + 1));
            out.push_back(time());
        }
        std::ranges::sort(out);
        return out[4];
    };
    double before = memory();
    const auto show = [&](const std::string &what)
    {
        time();
        const double now = memory();
        std::cout << std::format("{:12} {:+6.1f} MB, one net's RC {:7.2f} ms, passes {}\n", what, now - before, edits(), f.worked().passes);
        before = memory();
    };
    std::cout << std::format("{} cells, {} thread(s)\n", 7 * n + 4, threads);
    show("without");
    for (const char *passes : {"1", "2"})
    {
        f.option("crosstalk", "0");
        time();
        f.option("crosstalk_passes", passes);
        time();
        f.option("crosstalk", "1");
        show(std::format("{} passes", passes));
    }
    {
        const le::ext::ReadView view = f.session.read();
        f.engine->executor().set_concurrency(threads);
        const auto start = std::chrono::steady_clock::now();
        const auto glitches = f.engine->glitches(view, f.scenario);
        ASSERT_TRUE(glitches);
        std::cout << std::format("glitches     {:7.1f} ms, {} of them\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), (*glitches)->all().size());
    }
    // After the memory, which they would leave to be used again.
    for (const char *passes : {"0", "1", "2"})
    {
        f.option("crosstalk", *passes == '0' ? "0" : "1");
        if (*passes != '0')
            f.option("crosstalk_passes", passes);
        in_full();
        std::cout << std::format("{} passes in full {:8.1f} ms\n", passes, in_full());
    }
}
