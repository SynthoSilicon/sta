// Which neighbours are worked out as aggressors (STA-120).

#include "si/aggressors.hpp"
#include "search_fixture.hpp"

#include <gtest/gtest.h>
#include <le/parasitics.hpp>

using namespace sta;
using namespace sta::test;
using namespace sta::si;

namespace
{
    // n2 of the chain, coupled to `in` (0.4 pF in two places), n1 (0.3),
    // n3 (0.2), out (0.01) and, when asked, neighbours that aren't known (0.05).
    struct Coupled : Clocks
    {
        std::shared_ptr<parasitics::ParasiticCache> cache;
        std::shared_ptr<const parasitics::NetRc> victim;

        explicit Coupled(bool unknown = false, double scale = 1) : Clocks("chain")
        {
            {
                le::ext::WriteView view = session.write("extract");
                const le::RcCornerId corner = *view.create_rc_corner({.name = "typ", .coupling_scale = scale});
                le::ext::ParasiticsBuilder near;
                const std::uint32_t x = near.add_node(), y = near.add_node();
                near.add_pin(x, netlist->pin_occurrence(netlist->find_pin("u2/Z")));
                near.add_pin(y, netlist->pin_occurrence(netlist->find_pin("u3/A")));
                near.add_resistor(x, y, 100);
                const auto couple = [&](const char *name, const char *pin, std::initializer_list<std::pair<std::uint32_t, double>> farads)
                {
                    le::ext::ParasiticsBuilder far;
                    const std::uint32_t n = far.add_node();
                    far.add_pin(n, netlist->pin_occurrence(netlist->find_pin(pin)));
                    const auto other = far.create(view, corner, netlist->net_occurrence(netlist->find_net(name)), "mock");
                    ASSERT_TRUE(other) << name;
                    for (const auto &[node, value] : farads)
                        near.add_coupling(node, *other, n, value * pf);
                };
                couple("n3", "u3/Z", {{y, 0.2}});
                couple("n1", "u1/Z", {{x, 0.3}});
                couple("in", "u1/A", {{x, 0.1}, {y, 0.3}});
                couple("out", "u4/Z", {{y, 0.01}});
                if (unknown)
                    near.add_coupling(y, le::NetParasiticsId{}, 0, 0.05 * pf);
                EXPECT_TRUE(near.create(view, corner, netlist->net_occurrence(netlist->find_net("n2")), "mock"));
            }
            le::ext::ReadView view = session.read();
            cache = *engine->parasitics(view);
            victim = cache->find(netlist->find_net("n2"), *cache->corner("typ"));
            EXPECT_TRUE(victim);
        }

        std::vector<std::string> names(const std::vector<Aggressor> &all) const
        {
            std::vector<std::string> out;
            for (const Aggressor &a : all)
                out.push_back(a.net == sta::netlist::none ? "?" : netlist->nets()[a.net].name);
            return out;
        }
    };
    using Names = std::vector<std::string>;
}

TEST(CrosstalkAggressors, LargestCouplingFirst)
{
    Coupled f;
    const auto [all, small] = select_aggressors(*f.victim, *f.cache, 1 * pf, {.min_ratio = 0});
    EXPECT_EQ(f.names(all), (Names{"in", "n1", "n3", "out"}));
    EXPECT_TRUE(small.empty());
    EXPECT_NEAR(all[0].farads, 0.4 * pf, 1e-24);
    ASSERT_EQ(all[0].couplings.size(), 2u);
    EXPECT_NE(all[0].couplings[0].node, all[0].couplings[1].node);
}

// Their share alone says which count on their own, however many there are.
TEST(CrosstalkAggressors, SmallOnes)
{
    Coupled f;
    const auto by = [&](AggressorLimits limits, const std::function<bool(Index)> &excluded = {})
    {
        const auto [large, small] = select_aggressors(*f.victim, *f.cache, 1 * pf, limits, excluded);
        return std::pair(f.names(large), f.names(small));
    };
    EXPECT_EQ(by({}), std::pair(Names{"in", "n1", "n3"}, Names{"out"}));
    EXPECT_EQ(by({.min_ratio = 0.25}), std::pair(Names{"in", "n1"}, Names{"n3", "out"}));
    EXPECT_EQ(by({.min_ratio = 1}), std::pair(Names{}, Names{"in", "n1", "n3", "out"}));
    // With no chance they are quiet, and nobody asks about them.
    std::vector<Index> asked;
    EXPECT_EQ(by({.min_ratio = 0.25, .small_chance = 0}, [&](Index n) { asked.push_back(n); return false; }), std::pair(Names{"in", "n1"}, Names{}));
    EXPECT_EQ(asked.size(), 2u);
    const auto out_of = [&](const char *name) { return [&f, net = f.netlist->find_net(name)](Index n) { return n == net; }; };
    EXPECT_EQ(by({}, out_of("in")), std::pair(Names{"n1", "n3"}, Names{"out"}));
    EXPECT_EQ(by({}, out_of("out")), std::pair(Names{"in", "n1", "n3"}, Names{}));
}

// An estimate's neighbours have no net; all of them are one, large or small.
TEST(CrosstalkAggressors, UnknownNeighbours)
{
    Coupled f(true);
    const auto [large, small] = select_aggressors(*f.victim, *f.cache, 1 * pf, {}, [](Index) { return false; });
    EXPECT_EQ(f.names(large), (Names{"?", "in", "n1", "n3"}));
    EXPECT_NEAR(large[0].farads, 0.05 * pf, 1e-24);
    EXPECT_EQ(f.names(select_aggressors(*f.victim, *f.cache, 1 * pf, {.min_ratio = 0.25}).small), (Names{"?", "n3", "out"}));
}

TEST(CrosstalkAggressors, ScalesCoupling)
{
    Coupled f(false, 2);
    const auto all = select_aggressors(*f.victim, *f.cache, 1 * pf, {.min_ratio = 0}).large;
    ASSERT_EQ(all.size(), 4u);
    EXPECT_NEAR(all[0].farads, 0.8 * pf, 1e-24);
    EXPECT_NEAR(all[0].couplings[0].farads + all[0].couplings[1].farads, 0.8 * pf, 1e-24);
}
