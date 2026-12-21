// SPEF (STA-042, plan §5.6.3): parsing (name maps, units, triplets,
// *R_NET, errors with line numbers), parallel == serial, importing into
// NetParasitics for the linked netlist, and write -> read identity. The
// SPEF texts are written for these tests.

#include "engine/engine.hpp"
#include "parasitics/cache.hpp"
#include "parasitics/spef.hpp"

#include "design_fixture.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <format>
#include <string>

namespace
{
    namespace spef = sta::parasitics::spef;
    using sta::netlist::Index;
    using sta::test::DesignFixture;

    constexpr double fF = 1e-15;

    // The chain design (in -> u1 -> n1 -> u2 -> n2 -> u3 -> n3 -> u4 -> out).
    const char *const chain_spef = R"(*SPEF "IEEE 1481-1998"
*DESIGN "chain"
*DATE "today"
*VENDOR "tests"
*PROGRAM "by hand"
*VERSION "1"
*DESIGN_FLOW "EXTERNAL_LOADS" "PIN_CAP NONE"
*DIVIDER /
*DELIMITER :
*BUS_DELIMITER [ ]
*T_UNIT 1 NS
*C_UNIT 1 PF
*R_UNIT 1 KOHM
*L_UNIT 1 HENRY

// Names used below as *1, *2 and *3.
*NAME_MAP
*1 n1
*2 u1
*3 n2

*PORTS
in I
out O

*D_NET *1 0.004
*CONN
*I *2:Z O *C 1.5 2.5 *D INV_X1
*I u2:A I
*CAP
1 *1:1 0.001
2 *2:Z 0.001
3 u2:A 0.002
*RES
1 *2:Z *1:1 0.01
2 *1:1 u2:A 0.02
*END

*D_NET *3 0.003:0.0035:0.005
*CONN
*I u2:Z O
*I u3:A I
*CAP
1 u2:Z 0.001
2 u3:A 0.001
3 *3:1 n3:1 0.0005
*RES
1 u2:Z *3:1 0.005
2 *3:1 u3:A 0.005
*INDUC
1 u2:Z *3:1 1e-9
*END

*D_NET n3 0.002
*CONN
*I u3:Z O
*I u4:A I
*CAP
1 n3:1 0.001:0.002:0.003
*RES
1 u3:Z n3:1 0.01
2 n3:1 u4:A 0.01
*END

*R_NET out 0.003
*DRIVER u4:Z
*CELL INV_X1
*C2_R1_C1 0.002 0.05 0.001
*LOADS
*RC out 1.0
*END
*END

*D_NET in 0.001
*CONN
*P in I
*I u1:A I
*CAP
1 in 0.0005
2 u1:A 0.0005
*END

/* Not in the design. */
*D_NET nowhere 0.001
*CONN
*I u9:A I
*END
)";

    const char *const header = "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"x\"\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n";

    struct Imported
    {
        DesignFixture f{"chain"};
        std::shared_ptr<const sta::netlist::FlatNetlist> netlist = *f.link();
        spef::ImportStats stats;

        sta::Result<spef::ImportStats> read(const std::string &text, spef::ImportOptions options = {})
        {
            auto file = spef::parse(text, "chain.spef");
            if (!file)
                return std::unexpected(file.error());
            if (options.source.empty())
                options.source = "spef:chain.spef";
            le::ext::WriteView view = f.session.write("read spef");
            auto out = spef::import(view, *netlist, *file, options, &f.messages);
            if (!out)
                view.fail();
            return out;
        }

        const le::NetParasiticsData *object(std::string_view net, le::RcCornerId corner)
        {
            le::ext::ReadView view = f.session.read();
            const Index flat = netlist->find_net(net);
            for (le::NetParasiticsId id : view.root().get_rc_corner_net_parasitics(corner))
                if (netlist->net(view.root().get_net_parasitics(id)->net) == flat)
                    return view.root().get_net_parasitics(id);
            return nullptr;
        }

        le::NetParasiticsId id(std::string_view net, le::RcCornerId corner)
        {
            le::ext::ReadView view = f.session.read();
            const Index flat = netlist->find_net(net);
            for (le::NetParasiticsId id : view.root().get_rc_corner_net_parasitics(corner))
                if (netlist->net(view.root().get_net_parasitics(id)->net) == flat)
                    return id;
            return {};
        }
    };

    void expect_near_rel(double actual, double expected) { EXPECT_NEAR(actual, expected, std::abs(expected) * 1e-12 + 1e-40); }
}

TEST(Spef, ParsesNameMapUnitsTripletsAndReducedNets)
{
    auto file = spef::parse(chain_spef, "chain.spef");
    ASSERT_TRUE(file) << file.error().text;
    EXPECT_EQ(file->design, "chain");
    EXPECT_DOUBLE_EQ(file->c_unit, 1e-12);
    EXPECT_DOUBLE_EQ(file->r_unit, 1e3);
    ASSERT_EQ(file->nets.size(), 6u);
    const spef::Net &n1 = file->nets[0];
    EXPECT_EQ(n1.name, "n1");
    EXPECT_EQ(n1.line, 26u);
    ASSERT_EQ(n1.conns.size(), 2u);
    EXPECT_EQ(n1.conns[0].name, "u1:Z");
    EXPECT_EQ(n1.conns[0].direction, 'O');
    EXPECT_EQ(n1.conns[0].xy, (std::pair{1.5, 2.5}));
    EXPECT_EQ(n1.caps[0].a, "n1:1");
    expect_near_rel(n1.caps[0].value, 1 * fF);
    expect_near_rel(n1.res[1].value, 20);
    // A triplet's typical value; a coupling capacitance names two nodes.
    const spef::Net &n2 = file->nets[1];
    expect_near_rel(n2.total, 3.5 * fF);
    EXPECT_EQ(n2.caps[2].a, "n2:1");
    EXPECT_EQ(n2.caps[2].b, "n3:1");
    EXPECT_EQ(file->inductors, 1u);
    const spef::Net &out = file->nets[3];
    EXPECT_TRUE(out.reduced);
    EXPECT_EQ(out.driver, "u4:Z");
    ASSERT_TRUE(out.c2_r1_c1);
    expect_near_rel((*out.c2_r1_c1)[0], 2 * fF);
    expect_near_rel((*out.c2_r1_c1)[1], 50);
    expect_near_rel((*out.c2_r1_c1)[2], 1 * fF);

    // Other units and multipliers.
    auto scaled = spef::parse(std::string("*SPEF \"x\"\n*C_UNIT 10 FF\n*R_UNIT 2 MOHM\n*D_NET a 3\n*RES\n1 a:1 a:2 4\n*END\n"), "u.spef");
    ASSERT_TRUE(scaled) << scaled.error().text;
    expect_near_rel(scaled->nets[0].total, 30 * fF);
    expect_near_rel(scaled->nets[0].res[0].value, 8e6);
    auto bad_unit = spef::parse(std::string("*SPEF \"x\"\n*C_UNIT 1 PICOFARAD\n"), "u.spef");
    ASSERT_FALSE(bad_unit);
    EXPECT_EQ(bad_unit.error().id, "STA-PAR-005");
    EXPECT_NE(bad_unit.error().text.find("u.spef:2:"), std::string::npos) << bad_unit.error().text;
}

TEST(Spef, NamesBecomeLayoutEngineNames)
{
    spef::File file;
    EXPECT_EQ(spef::to_le_name("u_mid/u1", file), "u_mid/u1");
    EXPECT_EQ(spef::to_le_name("a\\[3\\]", file), "a[3]");
    EXPECT_EQ(spef::to_le_name("weird\\:name", file), "weird:name");
    file.divider = '.';
    file.bus_open = '<';
    file.bus_close = '>';
    EXPECT_EQ(spef::to_le_name("u_mid.u1.d<3>", file), "u_mid/u1/d[3]");
}

// Malformed files are errors naming the file and line.
TEST(Spef, MalformedFilesAreErrorsWithLineNumbers)
{
    struct Case
    {
        std::string text;
        std::size_t line;
        std::string what;
    };
    const std::string h = header;  // four lines
    for (const Case &c : std::vector<Case>{
             {h + "*D_NET a 1\n*CAP\n1 a:1 b:1 x\n*END\n", 7, "value"},
             {h + "*D_NET a 1\n*RES\n1 a:1 a:2 y\n*END\n", 7, "value"},
             {h + "*D_NET a 1\n*CAP\n1 a:1 1\n", 8, "*END"},
             {h + "*D_NET a 1\n*WIRES\n*END\n", 6, "*WIRES"},
             {h + "*D_NET a 1\n*CONN\n*I u1:A X\n*END\n", 7, "direction"},
             {h + "*D_NET a 1\n*END\nextra\n", 7, "extra"},
             {h + "*NOT_A_KEYWORD 1\n", 5, "*NOT_A_KEYWORD"},
             {h + "/* never closed\n", 5, "comment"},
             {"*D_NET a 1\n*END\n", 1, "*SPEF"},
         })
    {
        auto parsed = spef::parse(c.text, "bad.spef");
        ASSERT_FALSE(parsed) << c.text;
        EXPECT_EQ(parsed.error().id, "STA-PAR-004") << parsed.error().text;
        EXPECT_NE(parsed.error().text.find(std::format("bad.spef:{}:", c.line)), std::string::npos) << parsed.error().text;
        EXPECT_NE(parsed.error().text.find(c.what), std::string::npos) << parsed.error().text;
    }
}

// Each net is its own task; any thread count gives the same file.
TEST(Spef, ParallelParseMatchesSerial)
{
    std::string text = std::string(header) + "*NAME_MAP\n*1 net_one\n";
    for (int i = 0; i < 2000; ++i)
    {
        text += std::format("*D_NET n{} {}\n*CONN\n*I u{}:Z O\n*I u{}:A I\n*CAP\n1 n{}:1 {}\n2 n{}:1 n{}:1 0.5\n*RES\n1 u{}:Z n{}:1 {}\n2 n{}:1 u{}:A 7\n*END\n",
                            i, i + 1, i, i + 1, i, i * 0.25, i, (i + 1) % 2000, i, i, i + 3, i, i + 1);
    }
    auto serial = spef::parse(text, "big.spef");
    sta::util::Executor executor(4);
    auto parallel = spef::parse(text, "big.spef", &executor);
    ASSERT_TRUE(serial && parallel);
    ASSERT_EQ(serial->nets.size(), 2000u);
    ASSERT_EQ(parallel->nets.size(), serial->nets.size());
    for (std::size_t i = 0; i < serial->nets.size(); ++i)
    {
        const spef::Net &a = serial->nets[i], &b = parallel->nets[i];
        EXPECT_EQ(a.name, b.name);
        EXPECT_EQ(a.line, b.line);
        ASSERT_EQ(a.caps.size(), b.caps.size());
        ASSERT_EQ(a.res.size(), b.res.size());
        for (std::size_t k = 0; k < a.caps.size(); ++k)
            EXPECT_TRUE(a.caps[k].a == b.caps[k].a && a.caps[k].b == b.caps[k].b && a.caps[k].value == b.caps[k].value);
        for (std::size_t k = 0; k < a.res.size(); ++k)
            EXPECT_TRUE(a.res[k].a == b.res[k].a && a.res[k].b == b.res[k].b && a.res[k].value == b.res[k].value);
    }
    EXPECT_EQ(serial->nets[1999].line, 7u + 1999u * 11u);
    // An error in one task is reported as in a serial parse.
    std::string broken = text;
    broken.replace(broken.find("2 n1500:1 n1501:1 0.5"), 21, "2 n1500:1 n1501:1 x.5");
    auto bad_serial = spef::parse(broken, "big.spef");
    auto bad_parallel = spef::parse(broken, "big.spef", &executor);
    ASSERT_FALSE(bad_serial);
    ASSERT_FALSE(bad_parallel);
    EXPECT_EQ(bad_serial.error().text, bad_parallel.error().text);
}

// Importing maps nets, pins and ports to the linked netlist, mirrors
// couplings, keeps *R_NET's pi model and reports what it skipped.
TEST(Spef, ImportsIntoNetParasitics)
{
    Imported p;
    auto stats = p.read(chain_spef);
    ASSERT_TRUE(stats) << stats.error().text;
    EXPECT_EQ(stats->created, 5u);
    EXPECT_EQ(stats->replaced, 0u);
    EXPECT_EQ(stats->unknown_nets, 1u);
    EXPECT_EQ(p.f.count("STA-PAR-006"), 1u);
    EXPECT_EQ(p.f.count("STA-PAR-008"), 1u);
    {
        le::ext::ReadView view = p.f.session.read();
        EXPECT_EQ(view.root().get_rc_corner(stats->corner)->name, "default");
    }
    const le::NetParasiticsData *n1 = p.object("n1", stats->corner);
    ASSERT_TRUE(n1);
    EXPECT_EQ(n1->source, "spef:chain.spef");
    EXPECT_EQ(n1->node_count, 3);
    EXPECT_EQ(n1->node_names, (std::vector<std::string>{"u1:Z", "u2:A", "n1:1"}));
    ASSERT_EQ(n1->node_pins.size(), 2u);
    EXPECT_EQ(p.netlist->pin(n1->node_pins[0]), p.netlist->find_pin("u1/Z"));
    // Only one node had coordinates: none are kept.
    EXPECT_TRUE(n1->node_x.empty());

    // The engine reads them: Elmore from u1/Z to u2/A is 10·(1+2) + 20·2 (ohm·fF).
    le::ext::ExtensionContext ctx(p.f.session.handle(), "sta");
    auto engine = sta::engine(ctx);
    std::shared_ptr<sta::parasitics::ParasiticCache> cache;
    {
        le::ext::ReadView view = p.f.session.read();
        cache = *engine->parasitics(view);
    }
    auto rc = cache->find(p.netlist->find_net("n1"), stats->corner);
    ASSERT_TRUE(rc);
    const std::uint32_t driver = *rc->node_of(p.netlist->find_pin("u1/Z")), load = *rc->node_of(p.netlist->find_pin("u2/A"));
    expect_near_rel(rc->moments(driver, 1.0)->m1[load], 70 * fF);
    // n2's coupling to n3 is on both.
    auto n2 = cache->find(p.netlist->find_net("n2"), stats->corner), n3 = cache->find(p.netlist->find_net("n3"), stats->corner);
    ASSERT_TRUE(n2 && n3);
    ASSERT_EQ(n2->couplings.size(), 1u);
    EXPECT_EQ(n2->couplings[0].other, n3->id);
    EXPECT_EQ(n3->couplings.size(), 1u);
    expect_near_rel(n2->couplings[0].farads, 0.5 * fF);
    // The port net has its port; the *R_NET its pi model.
    auto in = cache->find(p.netlist->find_net("in"), stats->corner);
    ASSERT_TRUE(in);
    EXPECT_TRUE(in->node_of(p.netlist->find_port("in")));
    auto out = cache->find(p.netlist->find_net("out"), stats->corner);
    ASSERT_TRUE(out && out->reduced);
    expect_near_rel(out->reduced->c_near, 1 * fF);
    expect_near_rel(out->reduced->r, 50);
    expect_near_rel(out->reduced->c_far, 2 * fF);
    EXPECT_TRUE(out->node_of(p.netlist->find_pin("u4/Z")));
}

// Reading again replaces each net's object in place; scales and -path apply.
TEST(Spef, ReadingAgainReplacesAndScales)
{
    Imported p;
    auto first = p.read(chain_spef);
    ASSERT_TRUE(first);
    const le::NetParasiticsId before = p.id("n1", first->corner);
    auto again = p.read(chain_spef, {.corner = "default", .scale_res = 2.0, .scale_cap = 3.0});
    ASSERT_TRUE(again) << again.error().text;
    EXPECT_EQ(again->created, 0u);
    EXPECT_EQ(again->replaced, 5u);
    EXPECT_EQ(p.id("n1", first->corner), before);
    const le::NetParasiticsData *n1 = p.object("n1", first->corner);
    expect_near_rel(n1->res_ohms[0], 20);
    expect_near_rel(n1->cap_farads[0], 3 * fF);
    // The same nets read as an instance's: none of them is below u1.
    auto below = p.read(chain_spef, {.corner = "block", .path = "u1"});
    ASSERT_TRUE(below);
    EXPECT_EQ(below->created, 0u);
    EXPECT_EQ(below->unknown_nets, 6u);
}

// write -> read gives the same networks, couplings and pi models.
TEST(Spef, WriteThenReadIsIdentity)
{
    Imported p;
    auto first = p.read(chain_spef);
    ASSERT_TRUE(first);
    std::string written;
    {
        le::ext::ReadView view = p.f.session.read();
        written = spef::write(view, *p.netlist, first->corner);
    }
    auto second = p.read(written, {.corner = "again", .source = "spef:written.spef"});
    ASSERT_TRUE(second) << second.error().text << "\n" << written;
    EXPECT_EQ(second->created, 5u);
    EXPECT_EQ(second->unknown_nets, 0u);
    for (std::string_view net : {"in", "n1", "n2", "n3", "out"})
    {
        SCOPED_TRACE(net);
        const le::NetParasiticsData *a = p.object(net, first->corner), *b = p.object(net, second->corner);
        ASSERT_TRUE(a && b);
        EXPECT_EQ(a->node_count, b->node_count);
        EXPECT_EQ(a->node_names, b->node_names);
        EXPECT_EQ(a->node_pins, b->node_pins);
        EXPECT_EQ(a->node_pin_index.to_vector(), b->node_pin_index.to_vector());
        EXPECT_EQ(a->node_ports, b->node_ports);
        EXPECT_EQ(a->res_a.to_vector(), b->res_a.to_vector());
        EXPECT_EQ(a->res_b.to_vector(), b->res_b.to_vector());
        EXPECT_EQ(a->res_ohms.to_vector(), b->res_ohms.to_vector());
        EXPECT_EQ(a->cap_node.to_vector(), b->cap_node.to_vector());
        ASSERT_EQ(a->cap_farads.size(), b->cap_farads.size());
        for (std::size_t i = 0; i < a->cap_farads.size(); ++i)
            expect_near_rel(b->cap_farads[i], a->cap_farads[i]);
        EXPECT_EQ(a->cc_node.to_vector(), b->cc_node.to_vector());
        EXPECT_EQ(a->cc_other_node.to_vector(), b->cc_other_node.to_vector());
        ASSERT_EQ(a->cc_other.size(), b->cc_other.size());
        for (std::size_t i = 0; i < a->cc_other.size(); ++i)
        {
            const le::NetParasiticsData *ao = nullptr, *bo = nullptr;
            {
                le::ext::ReadView view = p.f.session.read();
                ao = view.root().get_net_parasitics(a->cc_other[i]);
                bo = view.root().get_net_parasitics(b->cc_other[i]);
            }
            ASSERT_TRUE(ao && bo);
            EXPECT_EQ(p.netlist->net(ao->net), p.netlist->net(bo->net));
            EXPECT_EQ(bo->rc_corner, second->corner);
            expect_near_rel(b->cc_farads[i], a->cc_farads[i]);
        }
        EXPECT_EQ(a->c1.has_value(), b->c1.has_value());
        if (a->c1)
        {
            expect_near_rel(*b->c1, *a->c1);
            expect_near_rel(*b->r, *a->r);
            expect_near_rel(*b->c2, *a->c2);
        }
    }
}
