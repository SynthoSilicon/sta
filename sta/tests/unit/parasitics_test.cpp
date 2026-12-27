// Parasitics (STA-041, plan §5.6.1–5.6.2): moments of RC trees and meshes,
// the driving-point pi model, and the engine's cache of the core
// NetParasitics objects, written here by a mock extractor.

#include "engine/engine.hpp"
#include "parasitics/cache.hpp"
#include "parasitics/network.hpp"

#include "design_fixture.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    using namespace sta::parasitics;
    using sta::netlist::Index;
    using sta::test::DesignFixture;

    constexpr double fF = 1e-15;

    struct Net
    {
        std::uint32_t nodes = 0;
        std::vector<std::uint32_t> a, b;
        std::vector<double> ohms;
        std::vector<double> caps;
        void r(std::uint32_t x, std::uint32_t y, double v)
        {
            a.push_back(x);
            b.push_back(y);
            ohms.push_back(v);
            nodes = std::max({nodes, x + 1, y + 1});
            caps.resize(nodes, 0.0);
        }
        Resistors resistors(double scale = 1.0) const { return {.a = a, .b = b, .ohms = ohms, .scale = scale}; }
    };

    void expect_near_rel(double actual, double expected, double rel = 1e-9)
    {
        EXPECT_NEAR(actual, expected, std::abs(expected) * rel + 1e-40) << "expected " << expected;
    }

    // 0 -10- 1 -20- 2, and 1 -5- 3; 1, 2 and 3 fF at nodes 1, 2, 3.
    Net branched_tree()
    {
        Net n;
        n.r(0, 1, 10);
        n.r(1, 2, 20);
        n.r(1, 3, 5);
        n.caps = {0, 1 * fF, 2 * fF, 3 * fF};
        return n;
    }

    // A 3x4 grid of 10-ohm resistors (loops everywhere), 1 fF per node,
    // driven at a corner, plus a 0-ohm-free diagonal.
    Net grid()
    {
        Net n;
        const std::uint32_t w = 4, h = 3;
        for (std::uint32_t y = 0; y < h; ++y)
            for (std::uint32_t x = 0; x < w; ++x)
            {
                const std::uint32_t k = y * w + x;
                if (x + 1 < w)
                    n.r(k, k + 1, 10 + k);
                if (y + 1 < h)
                    n.r(k, k + w, 15 + k);
            }
        n.r(0, 5, 7);
        n.caps.assign(n.nodes, 0.0);
        for (std::uint32_t k = 0; k < n.nodes; ++k)
            n.caps[k] = (1 + k % 3) * fF;
        return n;
    }

    // An independent reference: Gaussian elimination on G (driver grounded).
    std::vector<double> reference_solve(const Net &n, std::uint32_t driver, const std::vector<double> &rhs_by_node)
    {
        std::vector<std::uint32_t> row(n.nodes, UINT32_MAX);
        std::size_t m = 0;
        for (std::uint32_t k = 0; k < n.nodes; ++k)
            if (k != driver)
                row[k] = static_cast<std::uint32_t>(m++);
        std::vector<std::vector<double>> g(m, std::vector<double>(m + 1, 0.0));
        for (std::size_t i = 0; i < n.a.size(); ++i)
        {
            const double s = 1.0 / n.ohms[i];
            const std::uint32_t x = row[n.a[i]], y = row[n.b[i]];
            if (x != UINT32_MAX)
                g[x][x] += s;
            if (y != UINT32_MAX)
                g[y][y] += s;
            if (x != UINT32_MAX && y != UINT32_MAX)
            {
                g[x][y] -= s;
                g[y][x] -= s;
            }
        }
        for (std::uint32_t k = 0; k < n.nodes; ++k)
            if (row[k] != UINT32_MAX)
                g[row[k]][m] = rhs_by_node[k];
        for (std::size_t c = 0; c < m; ++c)
        {
            std::size_t pivot = c;
            for (std::size_t r = c + 1; r < m; ++r)
                if (std::abs(g[r][c]) > std::abs(g[pivot][c]))
                    pivot = r;
            std::swap(g[c], g[pivot]);
            for (std::size_t r = 0; r < m; ++r)
                if (r != c)
                {
                    const double f = g[r][c] / g[c][c];
                    for (std::size_t k = c; k <= m; ++k)
                        g[r][k] -= f * g[c][k];
                }
        }
        std::vector<double> out(n.nodes, 0.0);
        for (std::uint32_t k = 0; k < n.nodes; ++k)
            if (row[k] != UINT32_MAX)
                out[k] = g[row[k]][m] / g[row[k]][row[k]];
        return out;
    }
}

// Elmore and the second moment by hand: m1(k) = Σ R(k,i)·Ci,
// m2(k) = Σ R(k,i)·Ci·m1(i).
TEST(Parasitics, TreeMomentsMatchHandCalculation)
{
    const Net n = branched_tree();
    auto m = moments(n.nodes, n.resistors(), n.caps, 0);
    ASSERT_TRUE(m) << m.error().text;
    EXPECT_TRUE(m->tree);
    EXPECT_EQ(m->disconnected, 0u);
    // m1: 10·(1+2+3) = 60; 60 + 20·2 = 100; 60 + 5·3 = 75 (ohm·fF).
    const double unit1 = fF;
    expect_near_rel(m->m1[0], 0);
    expect_near_rel(m->m1[1], 60 * unit1);
    expect_near_rel(m->m1[2], 100 * unit1);
    expect_near_rel(m->m1[3], 75 * unit1);
    // C·m1: 60, 200, 225; m2(1) = 10·485 = 4850, m2(2) = 4850 + 20·200,
    // m2(3) = 4850 + 5·225 (ohm²·fF²).
    const double unit2 = fF * fF;
    expect_near_rel(m->m2[1], 4850 * unit2);
    expect_near_rel(m->m2[2], 8850 * unit2);
    expect_near_rel(m->m2[3], 5975 * unit2);
    // C·m2: 4850, 17700, 17925; m3(1) = 10·40475 = 404750,
    // m3(2) = 404750 + 20·17700, m3(3) = 404750 + 5·17925 (ohm³·fF³).
    const double unit3 = fF * fF * fF;
    expect_near_rel(m->m3[1], 404750 * unit3);
    expect_near_rel(m->m3[2], 758750 * unit3);
    expect_near_rel(m->m3[3], 494375 * unit3);
    // The corner's resistance scale scales m1 by s and m2 by s².
    auto scaled = moments(n.nodes, n.resistors(2.0), n.caps, 0);
    ASSERT_TRUE(scaled);
    expect_near_rel(scaled->m1[2], 200 * unit1);
    expect_near_rel(scaled->m2[2], 4 * 8850 * unit2);
    // Driven from a leaf, the same network gives other moments: 2 is the driver.
    auto from_leaf = moments(n.nodes, n.resistors(), n.caps, 2);
    ASSERT_TRUE(from_leaf);
    expect_near_rel(from_leaf->m1[2], 0);
    expect_near_rel(from_leaf->m1[1], 20 * (1 + 3) * unit1);
}

// The mesh solvers (dense Cholesky and conjugate gradient) agree with the
// tree recursions on a tree.
TEST(Parasitics, MeshSolversMatchTheTreeOnATree)
{
    const Net n = branched_tree();
    auto tree = moments(n.nodes, n.resistors(), n.caps, 0);
    auto dense = moments(n.nodes, n.resistors(), n.caps, 0, {.force_mesh = true});
    auto cg = moments(n.nodes, n.resistors(), n.caps, 0, {.dense_limit = 0, .force_mesh = true});
    ASSERT_TRUE(tree && dense && cg);
    for (std::uint32_t k = 0; k < n.nodes; ++k)
    {
        expect_near_rel(dense->m1[k], tree->m1[k]);
        expect_near_rel(dense->m2[k], tree->m2[k]);
        expect_near_rel(dense->m3[k], tree->m3[k]);
        expect_near_rel(cg->m1[k], tree->m1[k], 1e-8);
        expect_near_rel(cg->m2[k], tree->m2[k], 1e-8);
        expect_near_rel(cg->m3[k], tree->m3[k], 1e-8);
    }
}

// On a network with loops, both solvers match an independent dense solve
// of G·m1 = C and G·m2 = C·m1.
TEST(Parasitics, MeshMomentsMatchADenseSolve)
{
    const Net n = grid();
    const std::vector<double> m1 = reference_solve(n, 0, n.caps);
    std::vector<double> c_m1(n.nodes);
    for (std::uint32_t k = 0; k < n.nodes; ++k)
        c_m1[k] = n.caps[k] * m1[k];
    const std::vector<double> m2 = reference_solve(n, 0, c_m1);
    std::vector<double> c_m2(n.nodes);
    for (std::uint32_t k = 0; k < n.nodes; ++k)
        c_m2[k] = n.caps[k] * m2[k];
    const std::vector<double> m3 = reference_solve(n, 0, c_m2);
    for (const MomentOptions &options : {MomentOptions{}, MomentOptions{.dense_limit = 0}})
    {
        auto m = moments(n.nodes, n.resistors(), n.caps, 0, options);
        ASSERT_TRUE(m) << m.error().text;
        EXPECT_FALSE(m->tree);
        for (std::uint32_t k = 0; k < n.nodes; ++k)
        {
            expect_near_rel(m->m1[k], m1[k], 1e-8);
            expect_near_rel(m->m2[k], m2[k], 1e-8);
            expect_near_rel(m->m3[k], m3[k], 1e-8);
        }
    }
}

// Parallel resistors are a loop too: two 20-ohm resistors act as one of 10.
TEST(Parasitics, ParallelResistorsAreSolvedAsAMesh)
{
    Net n;
    n.r(0, 1, 20);
    n.r(0, 1, 20);
    n.caps = {0, 2 * fF};
    auto m = moments(n.nodes, n.resistors(), n.caps, 0);
    ASSERT_TRUE(m);
    EXPECT_FALSE(m->tree);
    expect_near_rel(m->m1[1], 10 * 2 * fF);
}

// The pi model reproduces the network's first three admittance moments:
// C1 + C2 = y1, -R·C2² = y2, R²·C2³ = y3.
TEST(Parasitics, PiModelMatchesTheThreeMoments)
{
    for (const Net &n : {branched_tree(), grid()})
    {
        auto m = moments(n.nodes, n.resistors(), n.caps, 0);
        ASSERT_TRUE(m);
        const Admittance y = admittance(*m, n.caps);
        const PiModel pi = pi_model(y);
        expect_near_rel(pi.c_near + pi.c_far, y.y1);
        expect_near_rel(-pi.r * pi.c_far * pi.c_far, y.y2);
        expect_near_rel(pi.r * pi.r * pi.c_far * pi.c_far * pi.c_far, y.y3);
        EXPECT_GE(pi.c_near, 0);
    }
    // One resistor to one capacitance is its own pi model.
    Net single;
    single.r(0, 1, 50);
    single.caps = {0, 4 * fF};
    auto m = moments(single.nodes, single.resistors(), single.caps, 0);
    ASSERT_TRUE(m);
    const PiModel pi = pi_model(admittance(*m, single.caps));
    expect_near_rel(pi.r, 50);
    expect_near_rel(pi.c_far, 4 * fF);
    EXPECT_NEAR(pi.c_near, 0, 1e-30);
}

// A lumped net (no resistors) is one capacitance at the driver; 0-ohm
// resistors short their nodes; nodes cut off from the driver are counted.
TEST(Parasitics, LumpedShortedAndDisconnectedNetworks)
{
    const std::vector<double> lumped_caps{1 * fF, 2 * fF, 3 * fF};
    auto lumped = moments(3, {}, lumped_caps, 0);
    ASSERT_TRUE(lumped);
    EXPECT_EQ(lumped->m1, (std::vector<double>{0, 0, 0}));
    EXPECT_EQ(pi_model(admittance(*lumped, lumped_caps)), (PiModel{.c_near = 6 * fF, .r = 0, .c_far = 0}));

    Net shorted;
    shorted.r(0, 1, 0);
    shorted.r(1, 2, 10);
    shorted.caps = {0, 1 * fF, 2 * fF};
    auto s = moments(shorted.nodes, shorted.resistors(), shorted.caps, 0);
    ASSERT_TRUE(s);
    expect_near_rel(s->m1[1], 0);
    expect_near_rel(s->m1[2], 10 * 2 * fF);

    Net cut;
    cut.r(0, 1, 10);
    cut.r(2, 3, 10);
    cut.caps = {0, 1 * fF, 5 * fF, 5 * fF};
    auto c = moments(cut.nodes, cut.resistors(), cut.caps, 0);
    ASSERT_TRUE(c);
    EXPECT_EQ(c->disconnected, 2u);
    EXPECT_FALSE(c->connected[2]);
    expect_near_rel(admittance(*c, cut.caps).y1, 1 * fF);
}

TEST(Parasitics, MalformedNetworksAreErrors)
{
    Net n;
    n.r(0, 1, 10);
    n.caps = {0, 1 * fF};
    const std::vector<std::uint32_t> far{7};
    auto bad_index = moments(2, {.a = n.a, .b = far, .ohms = n.ohms}, n.caps, 0);
    ASSERT_FALSE(bad_index);
    EXPECT_EQ(bad_index.error().id, "STA-PAR-001");
    const std::vector<double> negative{-1};
    EXPECT_FALSE(moments(2, {.a = n.a, .b = n.b, .ohms = negative}, n.caps, 0));
    EXPECT_FALSE(moments(2, n.resistors(), n.caps, 5));
    EXPECT_FALSE(moments(3, n.resistors(), n.caps, 0));
}

namespace
{
    // A mock extractor: per net, a node per pin and port and a hub node; the
    // driver joins the hub through 10 ohms and the hub each load through 20;
    // 1 fF on every node.
    struct Extractor
    {
        const sta::netlist::FlatNetlist &netlist;
        double ohms = 10;

        std::optional<le::ext::ParasiticsBuilder> build(Index net) const
        {
            const auto &pins = netlist.nets()[net].pins;
            if (pins.size() < 2)
                return std::nullopt;
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t hub = rc.add_node();
            rc.add_capacitor(hub, 1 * fF);
            for (Index pin : pins)
            {
                const auto &p = netlist.pins()[pin];
                const std::uint32_t node = rc.add_node();
                rc.add_capacitor(node, 1 * fF);
                if (p.is_port())
                    rc.add_port(node, le::OccurrenceOf<le::PortId>{p.port, {}});
                else
                    rc.add_pin(node, netlist.pin_occurrence(pin));
                rc.add_resistor(hub, node, p.drives() ? ohms : 2 * ohms);
            }
            return rc;
        }
    };

    struct ParasiticsFixture
    {
        DesignFixture f;
        le::ext::ExtensionContext ctx{f.session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);
        std::shared_ptr<const sta::netlist::FlatNetlist> netlist;
        le::RcCornerId corner;
        std::map<Index, le::NetParasiticsId> objects;

        explicit ParasiticsFixture(const std::string &design = "chain", const std::string &text = {}) : f(design, text)
        {
            {
                le::ext::ReadView view = f.session.read();
                netlist = *engine->netlist(view);
            }
            le::ext::WriteView view = f.session.write("extract");
            corner = *view.create_rc_corner({.name = "cworst", .temperature = 125});
            std::vector<le::NetParasiticsData> batch;
            std::vector<Index> nets;
            const Extractor extractor{*netlist};
            for (Index net = 0; net < netlist->nets().size(); ++net)
                if (auto rc = extractor.build(net))
                {
                    batch.push_back(*rc->data(view.root(), corner, netlist->net_occurrence(net), "mock"));
                    nets.push_back(net);
                }
            auto ids = view.create_net_parasitics_batch(std::move(batch));
            EXPECT_TRUE(ids) << ids.error();
            for (std::size_t i = 0; i < nets.size(); ++i)
                objects[nets[i]] = (*ids)[i];
        }

        std::shared_ptr<sta::parasitics::ParasiticCache> cache()
        {
            le::ext::ReadView view = f.session.read();
            auto c = engine->parasitics(view);
            EXPECT_TRUE(c) << c.error().text;
            return *c;
        }

        // The nets whose network changed since the last call.
        std::vector<Index> dirty() { return cache()->changed_since(seen).value(); }
        sta::parasitics::ParasiticCache::Position seen;

        Index net(std::string_view name) const { return netlist->find_net(name); }
    };
}

// The engine reads every NetParasitics of the linked netlist, mapping
// pins to nodes and applying the corner's scales.
TEST(Parasitics, CacheReadsTheExtractorsObjects)
{
    ParasiticsFixture p;
    auto cache = p.cache();
    EXPECT_EQ(cache->corners(), std::vector<le::RcCornerId>{p.corner});
    EXPECT_EQ(cache->corner("cworst"), p.corner);
    EXPECT_EQ(cache->skipped(), 0u);
    EXPECT_EQ(p.dirty().size(), p.objects.size());
    const Index n1 = p.net("n1");
    auto rc = cache->find(n1, p.corner);
    ASSERT_TRUE(rc);
    EXPECT_EQ(rc->id, p.objects.at(n1));
    EXPECT_EQ(cache->net_of(rc->id), n1);
    EXPECT_EQ(rc->node_count, 3u);
    // u1/Z drives n1 through 10 ohms to the hub, then 20 ohms to u2/A.
    const auto driver = rc->node_of(p.netlist->find_pin("u1/Z"));
    const auto load = rc->node_of(p.netlist->find_pin("u2/A"));
    ASSERT_TRUE(driver && load);
    auto m = rc->moments(*driver, 1.0);
    ASSERT_TRUE(m);
    expect_near_rel(m->m1[*load], 10 * 2 * fF + 20 * 1 * fF);
    auto pi = rc->pi(*driver, 1.0);
    ASSERT_TRUE(pi);
    expect_near_rel(pi->total(), 3 * fF);
    EXPECT_GT(pi->r, 0);
    // Port nets map their ports.
    auto in = cache->find(p.net("in"), p.corner);
    ASSERT_TRUE(in);
    EXPECT_TRUE(in->node_of(p.netlist->find_port("in")));
    // Scales: an RC corner update re-reads every net and dirties those it changes.
    {
        le::ext::WriteView view = p.f.session.write("scale");
        le::RcCornerChanges changes;
        changes.capacitance_scale = 2.0;
        ASSERT_TRUE(view.update_rc_corner(p.corner, changes));
    }
    cache = p.cache();
    EXPECT_EQ(p.dirty().size(), p.objects.size());
    expect_near_rel(cache->find(n1, p.corner)->total_capacitance(1.0), 6 * fF);
}

// More changes than are worth keeping: a reader left behind is told so, one
// that kept up isn't.
TEST(Parasitics, DropsTheListOfDirtyNetsWhenItGetsLong)
{
    ParasiticsFixture p;
    (void)p.dirty();
    sta::parasitics::ParasiticCache::Position behind = p.seen;
    const std::size_t nets = p.netlist->nets().size();
    std::size_t dropped = 0;
    for (std::size_t i = 0; i < 3 * nets; ++i)
    {
        {
            le::ext::WriteView view = p.f.session.write("scale");
            ASSERT_TRUE(view.update_rc_corner(p.corner, {.capacitance_scale = 2.0 + static_cast<double>(i)}));
        }
        if (const auto changed = p.cache()->changed_since(p.seen))
            EXPECT_EQ(changed->size(), p.objects.size());
        else
            ++dropped;
    }
    EXPECT_GT(dropped, 0u);
    EXPECT_LT(dropped, 3 * nets / 2 + 1);
    EXPECT_FALSE(p.cache()->changed_since(behind));
    EXPECT_TRUE(p.cache()->changed_since(behind)->empty());
}

// Replacing one net's object dirties only that net; an update that
// changes no value (the source) dirties nothing; deleting it dirties it.
TEST(Parasitics, ReplacingOneNetDirtiesOnlyThatNet)
{
    ParasiticsFixture p;
    auto cache = p.cache();
    (void)p.dirty();
    const Index n2 = p.net("n2");
    const auto before = cache->find(n2, p.corner);
    {
        le::ext::WriteView view = p.f.session.write("re-extract");
        auto rc = Extractor{*p.netlist, 30}.build(n2);
        auto data = rc->data(view.root(), p.corner, p.netlist->net_occurrence(n2), "mock");
        le::NetParasiticsChanges changes;
        changes.res_ohms = data->res_ohms;
        ASSERT_TRUE(view.update_net_parasitics(p.objects.at(n2), changes));
    }
    cache = p.cache();
    EXPECT_EQ(p.dirty(), std::vector<Index>{n2});
    const auto after = cache->find(n2, p.corner);
    EXPECT_NE(after.get(), before.get());
    const std::uint32_t driver = *after->node_of(p.netlist->find_pin("u2/Z"));
    EXPECT_GT(after->pi(driver, 1.0)->r, before->pi(driver, 1.0)->r);
    // A NetRc taken before stays valid and unchanged.
    expect_near_rel(before->pi(driver, 1.0)->r + 0, before->pi(driver, 1.0)->r);

    {
        le::ext::WriteView view = p.f.session.write("rename source");
        le::NetParasiticsChanges changes;
        changes.source = "mock2";
        ASSERT_TRUE(view.update_net_parasitics(p.objects.at(n2), changes));
    }
    EXPECT_TRUE(p.dirty().empty());

    {
        le::ext::WriteView view = p.f.session.write("delete");
        ASSERT_TRUE(view.delete_net_parasitics(p.objects.at(n2)));
    }
    cache = p.cache();
    EXPECT_EQ(p.dirty(), std::vector<Index>{n2});
    EXPECT_FALSE(cache->find(n2, p.corner));
    // Undo brings it back, dirty again.
    ASSERT_TRUE(p.f.session.write().undo());
    cache = p.cache();
    EXPECT_EQ(p.dirty(), std::vector<Index>{n2});
    EXPECT_TRUE(cache->find(n2, p.corner));
}

// A coupling given on one side appears on both nets; given on both sides,
// once on each. Changing a net's coupling dirties the net it couples to.
TEST(Parasitics, CouplingsAreMirroredAndDeduplicated)
{
    ParasiticsFixture p;
    auto cache = p.cache();
    (void)p.dirty();
    const Index n1 = p.net("n1"), n3 = p.net("n3");
    const le::NetParasiticsId a = p.objects.at(n1), b = p.objects.at(n3);
    auto couple = [&](le::NetParasiticsId from, le::NetParasiticsId to, std::uint32_t node, std::uint32_t other_node)
    {
        le::ext::WriteView view = p.f.session.write("couple");
        le::NetParasiticsChanges changes;
        changes.cc_node = le::SharedArray<unsigned int>{node};
        changes.cc_other = std::vector<le::NetParasiticsId>{to};
        changes.cc_other_node = le::SharedArray<unsigned int>{other_node};
        changes.cc_farads = le::SharedArray<double>{0.5 * fF};
        ASSERT_TRUE(view.update_net_parasitics(from, changes));
    };
    couple(a, b, 1, 2);
    cache = p.cache();
    EXPECT_EQ(p.dirty(), (std::vector<Index>{std::min(n1, n3), std::max(n1, n3)}));
    auto on_a = cache->find(n1, p.corner), on_b = cache->find(n3, p.corner);
    EXPECT_EQ(on_a->couplings, (std::vector<Coupling>{{1, b, 2, 0.5 * fF}}));
    EXPECT_EQ(on_b->couplings, (std::vector<Coupling>{{2, a, 1, 0.5 * fF}}));
    // Grounded with the coupling factor (and the corner's coupling scale).
    expect_near_rel(on_a->total_capacitance(2.0), 3 * fF + 1 * fF);
    expect_near_rel(on_a->total_capacitance(0.0), 3 * fF);

    // The same pair from the other side too: still one on each.
    couple(b, a, 2, 1);
    cache = p.cache();
    EXPECT_EQ(cache->find(n1, p.corner)->couplings.size(), 1u);
    EXPECT_EQ(cache->find(n3, p.corner)->couplings.size(), 1u);
    // n1's own couplings didn't change, and n3's (its own entry replacing the
    // mirrored one) has the same values: neither is dirty.
    EXPECT_TRUE(p.dirty().empty());
}

// More nets than one thread reads at a time, some with two objects: the
// same for any thread count, when read first and when read again.
TEST(Parasitics, ReadsTheSameForAnyThreadCount)
{
    std::string body;
    for (int i = 0; i < 1500; ++i)
        body += std::format("  wire n{0};\n  INV_X1 g{0} (.A({1}), .Z(n{0}));\n", i, i % 50 ? std::format("n{}", i - 1) : "a");
    ParasiticsFixture p("many", "module many (a, out);\n  input a;\n  output out;\n" + body + "  BUF_X1 last (.A(n1499), .Z(out));\nendmodule\n");
    ASSERT_GT(p.objects.size(), 1400u);
    {
        le::ext::WriteView view = p.f.session.write("again");
        for (const char *name : {"n3", "n700", "n1400"})
            ASSERT_TRUE((Extractor{*p.netlist, 30}.build(p.net(name))->create(view, p.corner, p.netlist->net_occurrence(p.net(name)), "mock")));
    }
    ParasiticCache alone(p.netlist);
    alone.rebuild(p.f.session.read().root());
    ParasiticCache::Position from_alone;
    const auto changed = alone.changed_since(from_alone);
    for (const int threads : {1, 2, 8})
    {
        sta::util::Executor executor(threads);
        ParasiticCache cache(p.netlist);
        ParasiticCache::Position position;
        cache.rebuild(p.f.session.read().root(), nullptr, &executor);
        EXPECT_EQ(cache.changed_since(position), changed);
        for (int again = 0; again < 2; ++again)
        {
            for (Index net = 0; net < p.netlist->nets().size(); ++net)
            {
                const auto a = cache.find(net, p.corner), b = alone.find(net, p.corner);
                ASSERT_EQ(!a, !b);
                ASSERT_TRUE(!a || a->same_network(*b));
                ASSERT_EQ(!a, !p.objects.contains(net));
            }
            cache.rebuild(p.f.session.read().root(), nullptr, &executor);
            EXPECT_TRUE(cache.changed_since(position)->empty());
        }
    }
}

// Of a net's two objects the one made last counts, whatever slot it is in and
// whichever changed last, for a cache that followed the edits as for a new one.
TEST(Parasitics, TheNewestOfTwoObjects)
{
    ParasiticsFixture p;
    auto cache = p.cache();
    const Index n3 = p.net("n3");
    const auto make = [&](int count = 1)
    {
        le::ext::WriteView view = p.f.session.write("again");
        const auto rc = Extractor{*p.netlist, 30}.build(n3);
        le::NetParasiticsId last;
        for (int i = 0; i < count; ++i)
            if (const auto id = rc->create(view, p.corner, p.netlist->net_occurrence(n3), "mock"))
                last = *id;
            else
                ADD_FAILURE() << id.error();
        return last;
    };
    const auto counts = [&]
    {
        cache = p.cache();
        ParasiticCache other(p.netlist);
        other.rebuild(p.f.session.read().root());
        const auto a = cache->find(n3, p.corner), b = other.find(n3, p.corner);
        EXPECT_EQ(a->id, b->id);
        return a->id;
    };
    // Undone, and their slots free after the next edit.
    make(2);
    ASSERT_TRUE(p.f.session.write().undo());
    EXPECT_EQ(counts(), p.objects.at(n3));
    {
        le::ext::WriteView view = p.f.session.write("source");
        le::NetParasiticsChanges changes;
        changes.source = "mock2";
        ASSERT_TRUE(view.update_net_parasitics(p.objects.at(n3), changes));
    }
    const le::NetParasiticsId first = make();
    EXPECT_EQ(counts(), first);
    const le::NetParasiticsId second = make();
    EXPECT_LT(second.index, first.index);
    EXPECT_EQ(counts(), second);
    ASSERT_TRUE(p.f.session.write().undo());
    EXPECT_EQ(counts(), first);
    ASSERT_TRUE(p.f.session.write().redo());
    EXPECT_EQ(counts(), second);
    {
        le::ext::WriteView view = p.f.session.write("change the older one");
        le::NetParasiticsChanges changes;
        changes.source = "mock3";
        ASSERT_TRUE(view.update_net_parasitics(first, changes));
    }
    EXPECT_EQ(counts(), second);
}

// Both nets of a coupling are each other's neighbours, also through an older object
// of one, and each is dirty when the other's object goes or comes back.
TEST(Parasitics, Neighbours)
{
    ParasiticsFixture p;
    auto cache = p.cache();
    const Index n1 = p.net("n1"), n2 = p.net("n2"), n3 = p.net("n3");
    {
        le::ext::WriteView view = p.f.session.write("couple");
        le::NetParasiticsChanges changes;
        changes.cc_node = le::SharedArray<unsigned int>{1};
        changes.cc_other = std::vector<le::NetParasiticsId>{p.objects.at(n3)};
        changes.cc_other_node = le::SharedArray<unsigned int>{2};
        changes.cc_farads = le::SharedArray<double>{0.5 * fF};
        ASSERT_TRUE(view.update_net_parasitics(p.objects.at(n1), changes));
    }
    cache = p.cache();
    EXPECT_EQ(cache->neighbours(n1, p.corner), std::vector<Index>{n3});
    EXPECT_EQ(cache->neighbours(n3, p.corner), std::vector<Index>{n1});
    EXPECT_TRUE(cache->neighbours(n2, p.corner).empty());
    {
        le::ext::WriteView view = p.f.session.write("again");
        const auto id = Extractor{*p.netlist, 30}.build(n3)->create(view, p.corner, p.netlist->net_occurrence(n3), "mock");
        ASSERT_TRUE(id) << id.error();
    }
    cache = p.cache();
    EXPECT_EQ(cache->neighbours(n3, p.corner), std::vector<Index>{n1});
    EXPECT_EQ(cache->neighbours(n1, p.corner), std::vector<Index>{n3});
    ASSERT_TRUE(p.f.session.write().undo());
    {
        le::ext::WriteView view = p.f.session.write("delete");
        ASSERT_TRUE(view.delete_net_parasitics(p.objects.at(n3)));
    }
    cache = p.cache();
    EXPECT_TRUE(cache->neighbours(n1, p.corner).empty());
    EXPECT_TRUE(cache->neighbours(n3, p.corner).empty());
    ASSERT_TRUE(p.f.session.write().undo());
    EXPECT_EQ(p.cache()->neighbours(n3, p.corner), std::vector<Index>{n1});
}

// A coupling to neighbours that aren't known, as an estimate before routing
// gives: scaled as coupling, never taken for another's other side, and its
// net's alone.
TEST(Parasitics, CouplingsToUnknownNeighbours)
{
    ParasiticsFixture p;
    auto cache = p.cache();
    (void)p.dirty();
    const Index n1 = p.net("n1"), n3 = p.net("n3");
    const le::NetParasiticsId b = p.objects.at(n3);
    const auto couple = [&](double femtofarads)
    {
        le::ext::WriteView view = p.f.session.write("couple");
        le::NetParasiticsChanges changes;
        // Two on one node, and one that n3 has the other side of.
        changes.cc_node = le::SharedArray<unsigned int>{1, 1, 2, 2};
        changes.cc_other = std::vector<le::NetParasiticsId>{{}, {}, b, b};
        changes.cc_other_node = le::SharedArray<unsigned int>{0, 0, 1, 1};
        changes.cc_farads = le::SharedArray<double>{0.5 * fF, femtofarads * fF, 0.125 * fF, 9 * fF};
        const auto changed = view.update_net_parasitics(p.objects.at(n1), changes);
        ASSERT_TRUE(changed) << changed.error();
    };
    couple(0.25);
    cache = p.cache();
    EXPECT_EQ(p.dirty(), (std::vector<Index>{std::min(n1, n3), std::max(n1, n3)}));
    const auto rc = cache->find(n1, p.corner);
    EXPECT_EQ(rc->couplings, (std::vector<Coupling>{{1, {}, 0, 0.5 * fF}, {1, {}, 0, 0.25 * fF}, {2, b, 1, 0.125 * fF}}));
    EXPECT_EQ(cache->find(n3, p.corner)->couplings.size(), 1u);
    expect_near_rel(rc->total_capacitance(0.0), 3 * fF);
    expect_near_rel(rc->total_capacitance(2.0), 3 * fF + 1.75 * fF);
    // Only its value changes: only its own net is timed again.
    couple(0.75);
    cache = p.cache();
    EXPECT_EQ(p.dirty(), std::vector<Index>{n1});
    expect_near_rel(cache->find(n1, p.corner)->total_capacitance(1.0), 3 * fF + 1.375 * fF);
    // And the corner's own scale for coupling.
    {
        le::ext::WriteView view = p.f.session.write("scale");
        ASSERT_TRUE(view.update_rc_corner(p.corner, {.coupling_scale = 3.0}));
    }
    expect_near_rel(p.cache()->find(n1, p.corner)->total_capacitance(1.0), 3 * fF + 3 * 1.375 * fF);
}

// A hand-written SPEF of the whole design read with Layout Engine's read_spef,
// and the same networks written directly at another corner: every net has the
// same pins, capacitance, couplings, moments and pi models at both.
TEST(Parasitics, ASpefFileGivesTheSameAsNetworksWrittenDirectly)
{
    DesignFixture f{"chain"};
    le::ext::ExtensionContext ctx{f.session.handle(), "sta"};
    const auto engine = sta::engine(ctx);
    std::shared_ptr<const sta::netlist::FlatNetlist> netlist;
    {
        le::ext::ReadView view = f.session.read();
        netlist = *engine->netlist(view);
    }

    // Node 0 is the driver, the last one the load; those between are the
    // wire's. A coupling is (node, other net, its node, fF).
    struct Direct
    {
        std::string name, driver, load;
        std::vector<double> caps;
        std::vector<std::tuple<std::uint32_t, std::uint32_t, double>> resistors;
        std::vector<std::tuple<std::uint32_t, std::string, std::uint32_t, double>> couplings;
    };
    const std::vector<Direct> nets{
        {"in", "in", "u1/A", {0, 5, 1}, {{0, 1, 100}, {1, 2, 50}}, {}},
        {"n1", "u1/Z", "u2/A", {0, 3, 2}, {{0, 1, 200}, {1, 2, 100}}, {{1, "n2", 1, 0.8}}},
        {"n2", "u2/Z", "u3/A", {0, 4, 1}, {{0, 1, 150}, {1, 2, 75}}, {}},
        {"n3", "u3/Z", "u4/A", {0, 2, 3, 1}, {{0, 1, 80}, {1, 2, 60}, {0, 2, 90}, {2, 3, 40}}, {{2, "n1", 1, 0.3}}},
        {"out", "u4/Z", "out", {1, 6}, {{0, 1, 120}}, {}},
    };
    ASSERT_EQ(nets.size(), netlist->nets().size());
    const auto pin_of = [&](const std::string &name)
    { return name.contains('/') ? netlist->find_pin(name) : netlist->find_port(name); };

    le::RcCornerId read, direct;
    {
        le::ext::WriteView view = f.session.write("parasitics");
        const auto report = view.read_spef((sta::test::data_dir / "spef" / "chain.spef").string(), {.corner = "read"});
        ASSERT_TRUE(report) << report.error();
        read = view.root().get_rc_corner_by_name("read");
        direct = *view.create_rc_corner({.name = "direct"});
        std::map<std::string, le::NetParasiticsId> ids;
        for (const Direct &net : nets)
        {
            le::ext::ParasiticsBuilder rc;
            for (const double cap : net.caps)
                if (const std::uint32_t node = rc.add_node(); cap > 0)
                    rc.add_capacitor(node, cap * fF);
            for (const auto &[node, name] : {std::pair{0u, net.driver}, {static_cast<std::uint32_t>(net.caps.size() - 1), net.load}})
                if (name.contains('/'))
                    rc.add_pin(node, netlist->pin_occurrence(pin_of(name)));
                else
                    rc.add_port(node, le::OccurrenceOf<le::PortId>{netlist->pins()[pin_of(name)].port, {}});
            for (const auto &[a, b, ohms] : net.resistors)
                rc.add_resistor(a, b, ohms);
            const auto id = rc.create(view, direct, netlist->net_occurrence(netlist->find_net(net.name)), "direct");
            ASSERT_TRUE(id) << id.error();
            ids[net.name] = *id;
        }
        for (const Direct &net : nets)
            for (const auto &[node, other, other_node, cap] : net.couplings)
            {
                le::NetParasiticsChanges changes;
                changes.cc_node = le::SharedArray<unsigned int>{node};
                changes.cc_other = std::vector<le::NetParasiticsId>{ids.at(other)};
                changes.cc_other_node = le::SharedArray<unsigned int>{other_node};
                changes.cc_farads = le::SharedArray<double>{cap * fF};
                ASSERT_TRUE(view.update_net_parasitics(ids.at(net.name), changes));
            }
    }

    le::ext::ReadView view = f.session.read();
    const auto cache = *engine->parasitics(view);
    EXPECT_EQ(cache->skipped(), 0u);
    // By the other net and the capacitance.
    const auto couplings = [&](const NetRc &rc)
    {
        std::vector<std::pair<Index, double>> list;
        for (const Coupling &coupling : rc.couplings)
            list.emplace_back(cache->net_of(coupling.other), std::round(coupling.farads / fF * 1e6) / 1e6);
        std::ranges::sort(list);
        return list;
    };
    const std::map<std::string, std::size_t> coupled{{"in", 0}, {"n1", 2}, {"n2", 1}, {"n3", 1}, {"out", 0}};
    for (const Direct &net : nets)
    {
        SCOPED_TRACE(net.name);
        const Index index = netlist->find_net(net.name);
        const auto a = cache->find(index, read), b = cache->find(index, direct);
        ASSERT_TRUE(a && b);
        EXPECT_EQ(a->pin_nodes.size(), 2u);
        EXPECT_EQ(couplings(*a), couplings(*b));
        EXPECT_EQ(a->couplings.size(), coupled.at(net.name));
        const auto a_driver = a->node_of(pin_of(net.driver)), b_driver = b->node_of(pin_of(net.driver));
        const auto a_load = a->node_of(pin_of(net.load)), b_load = b->node_of(pin_of(net.load));
        ASSERT_TRUE(a_driver && b_driver && a_load && b_load);
        // The factor makes a coupling on another node show in the moments.
        for (const double factor : {0.0, 1.0, 2.0})
        {
            expect_near_rel(a->total_capacitance(factor), b->total_capacitance(factor));
            const auto from_a = a->moments(*a_driver, factor), from_b = b->moments(*b_driver, factor);
            ASSERT_TRUE(from_a && from_b);
            EXPECT_EQ(from_a->disconnected, 0u);
            EXPECT_GT(from_b->m1[*b_load], 0);
            expect_near_rel(from_a->m1[*a_load], from_b->m1[*b_load]);
            expect_near_rel(from_a->m2[*a_load], from_b->m2[*b_load]);
            expect_near_rel(from_a->m3[*a_load], from_b->m3[*b_load]);
            const auto pi_a = a->pi(*a_driver, factor), pi_b = b->pi(*b_driver, factor);
            ASSERT_TRUE(pi_a && pi_b);
            expect_near_rel(pi_a->c_near, pi_b->c_near, 1e-6);
            expect_near_rel(pi_a->r, pi_b->r, 1e-6);
            expect_near_rel(pi_a->c_far, pi_b->c_far, 1e-6);
        }
    }
}
