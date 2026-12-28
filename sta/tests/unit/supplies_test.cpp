// Which supply each pin has (plan §5.11.2), from power intent and the netlist.

#include "design_fixture.hpp"
#include "engine/engine.hpp"
#include "report/supplies.hpp"
#include "upf/supplies.hpp"

#include <upf/intent.hpp>
#include <upf/reader.hpp>

#include <gtest/gtest.h>

#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using sta::netlist::Index;
    using sta::netlist::none;
    using sta::power::Origin;
    using sta::power::Supplies;

    void upf_lines(sta::test::DesignFixture &f, const std::vector<std::string_view> &lines)
    {
        upf::Messages messages;
        le::ext::WriteView view = f.session.write("upf");
        for (const std::string_view line : lines)
        {
            const auto done = upf::exec(view, line, "t.upf:1", messages);
            ASSERT_TRUE(done) << line << ": " << upf::describe(done.error());
        }
    }

    // The supplies of a design linked anew.
    struct Read
    {
        std::shared_ptr<const Supplies> s;

        explicit Read(sta::test::DesignFixture &f)
        {
            auto linked = f.link();
            EXPECT_TRUE(linked) << (linked ? "" : linked.error().text);
            le::ext::ReadView view = f.session.read();
            s = Supplies::build(view.root(), *linked, (*linked)->linked_cells(), &f.messages);
        }

        Index leaf(const std::string &name) const
        {
            const Index i = s->netlist()->find_instance(name);
            EXPECT_NE(i, none) << name;
            return i;
        }
        std::size_t pg(Index i, const std::string &pin) const
        {
            const auto &pins = s->cells()->leaves[i].cell->pg_pins;
            const auto at = std::ranges::find(pins, pin, &liberty::CompiledPgPin::name);
            EXPECT_NE(at, pins.end()) << pin;
            return static_cast<std::size_t>(at - pins.begin());
        }
        // The supply of `u1/VDD`, or "-".
        std::string power_pin(const std::string &name) const
        {
            const std::size_t slash = name.rfind('/');
            const Index i = leaf(name.substr(0, slash));
            return shown(s->pg_supply(i, pg(i, name.substr(slash + 1))));
        }
        Origin origin(const std::string &name) const
        {
            const std::size_t slash = name.rfind('/');
            const Index i = leaf(name.substr(0, slash));
            return s->pg_origin(i, pg(i, name.substr(slash + 1)));
        }
        // "POWER GROUND" of a signal pin or port.
        std::string rails(const std::string &name) const
        {
            const Index pin = s->netlist()->find_pin(name);
            EXPECT_NE(pin, none) << name;
            const sta::power::Rails rails = s->rails(pin);
            return shown(rails.power) + " " + shown(rails.ground);
        }
        std::string domain(const std::string &name) const
        {
            const Index d = s->domain(leaf(name));
            return d == none ? "-" : s->domains()[d].name;
        }
        std::string shown(Index supply) const { return supply == none ? "-" : std::string(s->name(supply)); }
    };

    // mv.upf's supplies and domains, without what a test adds.
    const std::vector<std::string_view> two_domains{
        "create_power_domain PD_AON -include_scope",
        "create_power_domain PD_CORE -elements {u_core}",
        "create_supply_port VDD_AON", "create_supply_net VDD_AON", "connect_supply_net VDD_AON -ports VDD_AON",
        "create_supply_port VDD_CORE", "create_supply_net VDD_CORE", "connect_supply_net VDD_CORE -ports VDD_CORE",
        "create_supply_port VSS", "create_supply_net VSS", "connect_supply_net VSS -ports VSS",
        "create_supply_net VDD_SW -domain PD_CORE",
        "create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}",
        "create_supply_set SS_CORE -function {power VDD_SW} -function {ground VSS}",
        "associate_supply_set SS_AON -handle PD_AON.primary",
        "associate_supply_set SS_CORE -handle PD_CORE.primary",
        "create_power_switch SW_CORE -domain PD_CORE -input_supply_port {vin VDD_CORE} -output_supply_port {vout VDD_SW} -control_port {sleep iso_en} -on_state {on vin {!sleep}}",
    };
    std::vector<std::string_view> with(std::vector<std::string_view> lines, const std::vector<std::string_view> &more)
    {
        lines.insert(lines.end(), more.begin(), more.end());
        return lines;
    }

    // Cells with several power pins, in the shape of mv: a register in the core, an
    // enabled path out through a level shifter and an isolation cell, and a header.
    const std::string mvx = R"(
module LSLH_MV_X1 (A, Z); input A; output Z; endmodule
module LSHL_MV_X1 (A, Z); input A; output Z; endmodule
module ISO_MV_X1 (A, ISO, Z); input A, ISO; output Z; endmodule
module HEADER_MV_X1 (SLEEP); input SLEEP; endmodule
module RDFF_MV_X1 (D, CK, SAVE, RESTORE, Q); input D, CK, SAVE, RESTORE; output Q; endmodule
module AOBUF_MV_X1 (A, Z); input A; output Z; endmodule
module core_blk (clk, d, en, q, k);
  input clk, d, en;
  output q, k;
  wire n1, d1;
  LSHL_MV_X1 u_in (.A(d), .Z(d1));
  RDFF_MV_X1 r1 (.D(d1), .CK(clk), .SAVE(en), .RESTORE(en), .Q(n1));
  BUF_X1 b1 (.A(n1), .Z(q));
  AOBUF_MV_X1 b2 (.A(n1), .Z(k));
  HEADER_MV_X1 sw (.SLEEP(en));
endmodule
module mvx (clk, d, iso_en, out, k);
  input clk, d, iso_en;
  output out, k;
  wire core_q, ls_out, iso_out, core_k;
  core_blk u_core (.clk(clk), .d(d), .en(iso_en), .q(core_q), .k(core_k));
  LSLH_MV_X1 u_ls (.A(core_q), .Z(ls_out));
  ISO_MV_X1 u_iso (.A(ls_out), .ISO(iso_en), .Z(iso_out));
  DFF_X1 r_out (.D(iso_out), .CK(clk), .Q(out));
  ISO_X1 u_iso2 (.A(core_k), .ISO(iso_en), .Z(k));
endmodule
)";
    std::string mv_library()
    {
        std::ifstream in(sta::test::liberty_data_dir / "sta_tt_0p9v_mv.lib");
        std::stringstream out;
        out << in.rdbuf();
        return out.str();
    }
    struct Mvx : sta::test::DesignFixture
    {
        Mvx() : DesignFixture("mvx", mvx, {mv_library()}) {}
    };
}

TEST(Supplies, EveryPinOfTheTwoDomainDesign)
{
    sta::test::DesignFixture f("mv");
    upf_lines(f, with(two_domains, {"set_level_shifter ls -domain PD_CORE -applies_to outputs -input_supply SS_CORE -output_supply SS_AON -location parent",
                                    "set_isolation iso -domain PD_CORE -applies_to outputs -clamp_value 0 -isolation_supply SS_AON -isolation_signal iso_en"}));
    const Read r(f);
    EXPECT_EQ(r.domain("u_core/r1"), "PD_CORE");
    EXPECT_EQ(r.domain("u_core/b1"), "PD_CORE");
    for (const char *name : {"u_aon/u_ls", "u_aon/u_iso", "u_aon/u_aob", "r_out"})
        EXPECT_EQ(r.domain(name), "PD_AON") << name;
    for (Index p = 0; p < r.s->netlist()->pins().size(); ++p)
    {
        const std::string name = r.s->netlist()->pin_name(p);
        EXPECT_EQ(r.rails(name), name.starts_with("u_core/") ? "VDD_SW VSS" : "VDD_AON VSS") << name;
    }
    EXPECT_EQ(r.origin("u_aon/u_ls/VDD"), Origin::strategy);
    EXPECT_EQ(r.origin("u_aon/u_iso/VDD"), Origin::strategy);
    EXPECT_EQ(r.origin("r_out/VDD"), Origin::domain);
    for (const char *id : {"STA-UPF-001", "STA-UPF-002", "STA-UPF-003", "STA-UPF-004", "STA-UPF-005", "STA-UPF-006", "STA-UPF-007"})
        EXPECT_EQ(f.count(id), 0u) << id;
}

TEST(Supplies, ThroughPowerSwitches)
{
    sta::test::DesignFixture f("mv");
    upf_lines(f, two_domains);
    const Read r(f);
    const Index in = r.s->find("VDD_CORE"), out = r.s->find("VDD_SW");
    ASSERT_NE(in, none);
    ASSERT_NE(out, none);
    EXPECT_NE(in, out);
    EXPECT_EQ(r.s->find("SW_CORE/vin"), in);
    EXPECT_EQ(r.s->find("SS_CORE.power"), out);
    EXPECT_EQ(r.s->find("PD_CORE.primary.power"), out);
    EXPECT_EQ(r.s->find("nothing"), none);
    ASSERT_EQ(r.s->supplies()[out].switches.size(), 1u);
    const sta::power::Switch &one = r.s->switches()[r.s->supplies()[out].switches[0]];
    EXPECT_EQ(one.inputs, std::vector<Index>{in});
    EXPECT_EQ(one.output, out);
    EXPECT_TRUE(r.s->supplies()[in].switches.empty());
}

TEST(Supplies, OfCellsWithSeveralPowerPins)
{
    Mvx f;
    upf_lines(f, with(two_domains, {"set_retention ret -domain PD_CORE -retention_supply SS_AON -save_signal {iso_en high} -restore_signal {iso_en low}",
                                    "set_level_shifter ls -domain PD_CORE -applies_to both", "set_isolation iso -domain PD_CORE -isolation_supply SS_AON -isolation_signal iso_en"}));
    const Read r(f);
    // The register keeps its state from the retention supply.
    EXPECT_EQ(r.power_pin("u_core/r1/VDD"), "VDD_SW");
    EXPECT_EQ(r.power_pin("u_core/r1/VDDB"), "VDD_AON");
    EXPECT_EQ(r.rails("u_core/r1/D"), "VDD_SW VSS");
    EXPECT_EQ(r.rails("u_core/r1/SAVE"), "VDD_AON VSS");
    // Level shifters without supplies of their own have those at their two sides.
    EXPECT_EQ(r.power_pin("u_ls/VDDL"), "VDD_SW");
    EXPECT_EQ(r.power_pin("u_ls/VDD"), "VDD_AON");
    EXPECT_EQ(r.rails("u_ls/A"), "VDD_SW VSS");
    EXPECT_EQ(r.rails("u_ls/Z"), "VDD_AON VSS");
    EXPECT_EQ(r.power_pin("u_core/u_in/VDD"), "VDD_AON");
    EXPECT_EQ(r.power_pin("u_core/u_in/VDDL"), "VDD_SW");
    // An isolation cell is held up by the isolation supply, its other pin is the domain's.
    EXPECT_EQ(r.power_pin("u_iso/VDDB"), "VDD_AON");
    EXPECT_EQ(r.power_pin("u_iso/VDD"), "VDD_AON");
    EXPECT_EQ(r.origin("u_iso/VDDB"), Origin::strategy);
    EXPECT_EQ(r.origin("u_iso/VDD"), Origin::domain);
    // The one other supply of the core's domain.
    EXPECT_EQ(r.power_pin("u_core/b2/VDD"), "VDD_SW");
    EXPECT_EQ(r.rails("u_core/b2/Z"), "VDD_AON VSS");
    // The domain's only switch.
    EXPECT_EQ(r.power_pin("u_core/sw/VDD"), "VDD_CORE");
    EXPECT_EQ(r.power_pin("u_core/sw/VVDD"), "VDD_SW");
    EXPECT_EQ(f.count("STA-UPF-007"), 0u);
}

TEST(Supplies, StrategiesSuppliesBeforeWhatIsAround)
{
    Mvx f;
    upf_lines(f, with(two_domains, {"create_supply_net VDD_X", "create_supply_set SS_X -function {power VDD_X} -function {ground VSS}",
                                    "create_supply_net VDD_Y", "create_supply_set SS_Y -function {power VDD_Y} -function {ground VSS}",
                                    "set_level_shifter all -domain PD_CORE -applies_to both -output_supply SS_X", "set_level_shifter one -domain PD_CORE -elements {u_core/q} -input_supply SS_Y",
                                    "set_isolation all -domain PD_CORE -isolation_supply SS_X -isolation_signal iso_en", "set_isolation one -domain PD_CORE -elements {u_core/q} -isolation_supply SS_Y -isolation_signal iso_en",
                                    "set_isolation none -domain PD_AON -no_isolation"}));
    const Read r(f);
    // The strategy that names the port, through the level shifter before it.
    EXPECT_EQ(r.power_pin("u_ls/VDDL"), "VDD_Y");
    EXPECT_EQ(r.power_pin("u_ls/VDD"), "VDD_AON");
    EXPECT_EQ(r.power_pin("u_iso/VDDB"), "VDD_Y");
    EXPECT_EQ(r.power_pin("u_core/u_in/VDDL"), "VDD_X");
    // One without a backup pin runs on the isolation supply.
    EXPECT_EQ(r.power_pin("u_iso2/VDD"), "VDD_X");
}

TEST(Supplies, StrategyOfTheCellsItNamesAndOfItsSourceAndSink)
{
    Mvx f;
    // b2, which drives u_iso2, is then on the core's supply.
    upf_lines(f, with(two_domains, {"create_supply_net VDD_X", "create_supply_set SS_X -function {power VDD_X} -function {ground VSS}",
                                    "create_supply_net VDD_Y", "create_supply_set SS_Y -function {power VDD_Y} -function {ground VSS}",
                                    "connect_supply_net VDD_SW -pins {u_core/b2/VDDB}",
                                    "set_isolation wrong -domain PD_CORE -isolation_supply SS_Y -isolation_signal iso_en -sink SS_CORE",
                                    "set_isolation right -domain PD_CORE -isolation_supply SS_AON -isolation_signal iso_en -source SS_CORE",
                                    "set_isolation named -domain PD_AON -isolation_supply SS_X -isolation_signal iso_en -instance {{u_iso A}}"}));
    const Read r(f);
    EXPECT_EQ(r.power_pin("u_iso/VDDB"), "VDD_X");
    EXPECT_EQ(r.power_pin("u_iso2/VDD"), "VDD_AON");
}

TEST(Supplies, StrategiesOfPrimarySuppliesThatNoCommandGives)
{
    // Neither the domains' supplies nor SS_TOP have nets.
    Mvx f;
    upf_lines(f, {"create_power_domain PD_AON -include_scope", "create_power_domain PD_CORE -elements {u_core}", "create_supply_set SS_TOP", "associate_supply_set SS_TOP -handle PD_AON.primary",
                  "create_supply_net VX", "create_supply_set SS_X -function {power VX}",
                  "set_isolation wrong -domain PD_CORE -isolation_supply SS_X -isolation_signal iso_en -source PD_AON",
                  "set_isolation right -domain PD_CORE -isolation_supply SS_TOP -isolation_signal iso_en -source PD_CORE"});
    const Read r(f);
    const Index top = r.s->find("PD_AON.primary.power");
    ASSERT_NE(top, none);
    EXPECT_EQ(r.s->find("SS_TOP.power"), top);
    EXPECT_NE(r.s->find("PD_CORE.primary.power"), top);
    const Index iso = r.leaf("u_iso");
    EXPECT_EQ(r.s->pg_supply(iso, r.pg(iso, "VDDB")), top);
    EXPECT_EQ(r.origin("u_iso/VDDB"), Origin::strategy);
}

TEST(Supplies, ConnectionsInTheirOrder)
{
    Mvx f;
    {
        // The netlist connects the core's buffer, the output's register and a pin to a net of its own.
        le::ext::WriteView view = f.session.write("pg");
        for (const char *net : {"VDD_AON", "VDD_CORE", "vdd_other"})
            ASSERT_TRUE(view.create_net({.schematic = f.schematic, .name = net}));
        f.connect(view, "r_out", "VDD", "VDD_CORE");
        f.connect(view, "u_iso", "VDD", "VDD_CORE");
        f.connect(view, "u_iso2", "VDD", "vdd_other");
        f.connect(view, "u_ls", "VDD", "VDD_AON");
    }
    {
        const Read bare(f); // no power intent
        EXPECT_EQ(bare.power_pin("r_out/VDD"), "VDD_CORE");
        EXPECT_EQ(bare.origin("r_out/VDD"), Origin::netlist);
        EXPECT_EQ(bare.power_pin("r_out/VSS"), "-");
        EXPECT_EQ(bare.rails("r_out/D"), "VDD_CORE -");
        EXPECT_EQ(bare.domain("r_out"), "-");
        EXPECT_EQ(f.count("STA-UPF-005"), 0u);
    }
    upf_lines(f, with(two_domains, {"create_supply_net VDD_X", "create_supply_net VDD_Y", "connect_supply_net VDD_X -pg_type {primary_power {u_core u_iso}}",
                                    "connect_supply_net VDD_Y -pg_type {primary_power {u_core/b1}}", "connect_supply_net VDD_Y -pins {u_core/b2/VDDB u_ls/VDD}"}));
    const Read r(f);
    EXPECT_EQ(r.power_pin("u_core/b2/VDDB"), "VDD_Y");
    EXPECT_EQ(r.origin("u_core/b2/VDDB"), Origin::pin);
    EXPECT_EQ(r.power_pin("u_core/b2/VDD"), "VDD_X");
    EXPECT_EQ(r.origin("u_core/b2/VDD"), Origin::pg_type);
    EXPECT_EQ(r.power_pin("u_core/b1/VDD"), "VDD_Y"); // the more specific
    EXPECT_EQ(r.power_pin("u_iso/VDD"), "VDD_X");     // before the netlist
    EXPECT_EQ(r.power_pin("u_ls/VDD"), "VDD_Y");
    EXPECT_EQ(r.power_pin("r_out/VDD"), "VDD_CORE");  // before the domain
    EXPECT_EQ(r.origin("r_out/VDD"), Origin::netlist);
    EXPECT_EQ(r.power_pin("r_out/VSS"), "VSS");
    EXPECT_EQ(r.power_pin("u_iso2/VDD"), "vdd_other");
    EXPECT_EQ(f.count("STA-UPF-005"), 1u);
    ASSERT_EQ(f.count("STA-UPF-006"), 1u);
    const std::string text = f.messages.count("STA-UPF-006")->first_text;
    EXPECT_NE(text.find("u_iso/VDD (VDD_X in the power intent, VDD_CORE in the netlist)"), std::string::npos) << text;
    EXPECT_NE(text.find("u_ls/VDD (VDD_Y in the power intent, VDD_AON in the netlist)"), std::string::npos) << text;
}

TEST(Supplies, OfANetThatADesignPortIsOn)
{
    // The block's own power port and net have other names than the supply.
    sta::test::DesignFixture f("blk", R"(
module sub (a, z, pwr); input a, pwr; output z;
  INV_X1 g (.A(a), .Z(z));
endmodule
module blk (a, z, p); input a, p; output z;
  sub s (.a(a), .z(z), .pwr(p));
endmodule
)");
    le::SchematicId sub;
    {
        le::ext::WriteView view = f.session.write("pg");
        const le::Root &root = view.root();
        sub = root.get_design_schematic(root.get_instance(root.get_instance_by_name(f.schematic, "s"))->reference_design);
        f.connect(view, "g", "VDD", "pwr", sub);
    }
    upf_lines(f, {"create_power_domain PD", "create_supply_net VDD", "create_supply_net VDD2", "create_supply_set PD.primary -update -function {power VDD2}", "connect_supply_net VDD -ports p"});
    const Read r(f);
    EXPECT_EQ(r.power_pin("s/g/VDD"), "VDD");
    EXPECT_EQ(f.count("STA-UPF-005"), 0u);
}

TEST(Supplies, NestedAndExcludedInstances)
{
    Mvx f;
    upf_lines(f, {"create_power_domain TOP -include_scope", "create_power_domain CORE -elements {u_core} -exclude_elements {u_core/b1}", "create_power_domain ONE -elements {u_core/b2 r_out}"});
    const Read r(f);
    EXPECT_EQ(r.domain("u_core/r1"), "CORE");
    EXPECT_EQ(r.domain("u_core/b1"), "TOP");
    EXPECT_EQ(r.domain("u_core/b2"), "ONE");
    EXPECT_EQ(r.domain("r_out"), "ONE");
    EXPECT_EQ(r.domain("u_ls"), "TOP");
    // A domain without supply nets still has supplies, that its states can name.
    EXPECT_EQ(r.power_pin("r_out/VDD"), "ONE.primary.power");
}

TEST(Supplies, ScopesHaveTheirOwnNets)
{
    Mvx f;
    upf_lines(f, {"create_power_domain TOP -include_scope", "create_supply_net VDD", "create_supply_net VSS", "set_domain_supply_net TOP -primary_power_net VDD -primary_ground_net VSS",
                  "set_scope u_core", "create_supply_port VDDC", "create_supply_net VDDC", "create_supply_net VSS", "create_supply_port VSS", "create_power_domain CORE",
                  "set_domain_supply_net CORE -primary_power_net VDDC -primary_ground_net VSS", "set_scope /", "connect_supply_net VDD -ports u_core/VDDC", "connect_supply_net VSS -ports u_core/VSS"});
    const Read r(f);
    EXPECT_EQ(r.domain("u_core/b1"), "u_core/CORE");
    EXPECT_EQ(r.rails("u_core/b1/A"), "VDD VSS");
    EXPECT_EQ(r.rails("r_out/D"), "VDD VSS");
    const auto &names = r.s->supplies()[r.s->find("VDD")].names;
    EXPECT_TRUE(std::ranges::contains(names, "u_core/VDDC"));
}

TEST(Supplies, OfPorts)
{
    sta::test::DesignFixture f("mv");
    upf_lines(f, with(two_domains, {"create_supply_net VDD_IN", "create_supply_set SS_IN -function {power VDD_IN}", "create_supply_net VDD_OUT", "create_supply_set SS_OUT -function {power VDD_OUT} -function {ground VSS}",
                                    "set_port_attributes -ports {d} -driver_supply SS_IN", "set_port_attributes -ports {out} -driver_supply SS_IN",
                                    "set_port_attributes -elements {.} -applies_to outputs -receiver_supply SS_OUT", "set_port_attributes -ports {iso_en} -related_power_port VDD_CORE"}));
    const Read r(f);
    EXPECT_EQ(r.rails("d"), "VDD_IN VSS"); // the ground is the domain's
    EXPECT_EQ(r.rails("clk"), "VDD_AON VSS");
    EXPECT_EQ(r.rails("iso_en"), "VDD_CORE VSS");
    EXPECT_EQ(r.rails("out"), "VDD_OUT VSS"); // what drives an output is inside
}

TEST(Supplies, WhatIsNamedCloserWinsForPorts)
{
    sta::test::DesignFixture f("mv");
    upf_lines(f, with(two_domains, {"set_port_attributes -ports {d} -driver_supply SS_CORE", "set_port_attributes -elements {.} -exclude_ports {clk} -driver_supply SS_CORE", "set_port_attributes -ports {iso_en} -driver_supply SS_AON"}));
    const Read r(f);
    EXPECT_EQ(r.rails("d"), "VDD_SW VSS");
    EXPECT_EQ(r.rails("clk"), "VDD_AON VSS");
    EXPECT_EQ(r.rails("iso_en"), "VDD_AON VSS");
}

TEST(Supplies, SaysWhatIsMissing)
{
    Mvx f;
    upf_lines(f, {"create_power_domain CORE -elements {u_core}", "create_supply_net VDD", "create_supply_net VDD_SW", "create_supply_net VSS",
                  "set_domain_supply_net CORE -primary_power_net VDD_SW -primary_ground_net VSS", "create_power_switch S1 -domain CORE -input_supply_port {i VDD} -output_supply_port {o VDD_SW}",
                  "create_power_switch S2 -domain CORE -input_supply_port {i VDD} -output_supply_port {o VDD_SW}", "create_power_domain CORE2 -elements {u_core}", "connect_supply_net VDD -pins {u_core/b1/NOPE}"});
    const Read r(f);
    EXPECT_EQ(r.domain("u_core/b1"), "CORE2");
    EXPECT_EQ(f.count("STA-UPF-002"), 1u);
    ASSERT_EQ(f.count("STA-UPF-003"), 1u);
    EXPECT_EQ(f.messages.count("STA-UPF-003")->first_text, "4 cells are in no power domain: u_ls, u_iso, r_out, ...");
    ASSERT_EQ(f.count("STA-UPF-004"), 1u);
    EXPECT_NE(f.messages.count("STA-UPF-004")->first_text.find("u_core/b1/NOPE (BUF_X1)"), std::string::npos);
    EXPECT_EQ(r.power_pin("u_ls/VDD"), "-");
}

TEST(Supplies, DoesNotGuessBetweenTwo)
{
    Mvx f;
    // Two supplies the always-on buffer could be on, and two switches the header could be of.
    upf_lines(f, with(two_domains, {"create_supply_net VDD_X", "create_supply_set SS_X -function {power VDD_X} -function {ground VSS}", "create_power_domain PD_CORE -update -available_supplies {SS_AON SS_X}",
                                    "create_power_switch SW2 -domain PD_CORE -input_supply_port {vin VDD_X} -output_supply_port {vout VDD_SW}"}));
    const Read r(f);
    EXPECT_EQ(r.power_pin("u_core/b2/VDDB"), "-");
    EXPECT_EQ(r.power_pin("u_core/sw/VDD"), "-");
    EXPECT_EQ(r.power_pin("u_core/sw/VVDD"), "-");
    EXPECT_EQ(r.power_pin("u_core/sw/VSS"), "VSS");
    EXPECT_EQ(r.rails("u_core/b2/Z"), "- VSS");
    EXPECT_EQ(f.count("STA-UPF-007"), 1u);
    EXPECT_EQ(r.s->supplies()[r.s->find("VDD_SW")].switches.size(), 2u);
}

TEST(Supplies, NamedSwitchCellsAndNoOtherSupply)
{
    Mvx f;
    upf_lines(f, with(two_domains, {"create_supply_net VDD_X", "create_power_switch SW2 -domain PD_AON -input_supply_port {vin VDD_AON} -output_supply_port {vout VDD_X} -instances {u_core/sw}"}));
    const Read r(f);
    EXPECT_EQ(r.power_pin("u_core/sw/VDD"), "VDD_AON");
    EXPECT_EQ(r.power_pin("u_core/sw/VVDD"), "VDD_X");
    // The core's supply is switched, so an always-on cell's other supply isn't that one.
    EXPECT_EQ(r.power_pin("u_core/b2/VDDB"), "-");
    // The top's isn't.
    EXPECT_EQ(r.power_pin("u_iso/VDDB"), "VDD_AON");
}

TEST(Supplies, PowerIntentOfAnotherDesign)
{
    sta::test::DesignFixture f("mv");
    upf_lines(f, two_domains);
    {
        le::ext::ReadView view = f.session.read();
        const le::Root &root = view.root();
        f.top = root.get_design_by_name(root.get_library_by_name("d_mv"), "core_blk");
    }
    const Read r(f);
    EXPECT_TRUE(r.s->supplies().empty());
    EXPECT_EQ(r.rails("r1/D"), "- -");
    EXPECT_EQ(r.domain("r1"), "-");
    ASSERT_EQ(f.count("STA-UPF-001"), 1u);
    EXPECT_EQ(f.messages.count("STA-UPF-001")->first_text, "the power intent is for design mv, not core_blk: it isn't used");
}

TEST(Supplies, ObjectsThatAreGone)
{
    Mvx f;
    upf_lines(f, with(two_domains, {"set_isolation iso -domain PD_CORE -isolation_supply SS_AON -isolation_signal iso_en -elements {u_core/q}", "connect_supply_net VDD_CORE -pins {u_ls/VDDL}",
                                    "set_port_attributes -ports {k} -receiver_supply SS_CORE"}));
    {
        le::ext::WriteView view = f.session.write("delete");
        const le::Root &root = view.root();
        ASSERT_TRUE(view.delete_instance(root.get_instance_by_name(f.schematic, "u_ls")));
        ASSERT_TRUE(view.delete_instance(root.get_instance_by_name(f.schematic, "u_core")));
        // Something else in their places.
        f.add(view, "u_new", "INV_X1", {});
        f.add(view, "u_new2", "INV_X1", {});
    }
    const Read r(f);
    EXPECT_EQ(r.domain("u_new"), "PD_AON");
    EXPECT_EQ(r.domain("u_new2"), "PD_AON");
    EXPECT_EQ(r.power_pin("u_new/VDD"), "VDD_AON");
}

namespace
{
    // The engine's supplies, kept from one reading to the next.
    struct Kept
    {
        Mvx f;
        le::ext::ExtensionContext ctx{f.session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);

        Kept() { upf_lines(f, with(two_domains, {"set_retention ret -domain PD_CORE -retention_supply SS_AON -save_signal {iso_en high} -restore_signal {iso_en low}"})); }

        std::shared_ptr<const Supplies> read()
        {
            le::ext::ReadView view = ctx.read();
            auto s = engine->supplies(view);
            EXPECT_TRUE(s) << (s ? "" : s.error().text);
            return s ? *s : nullptr;
        }
        std::string pin(const std::string &name)
        {
            const auto s = read();
            const std::size_t slash = name.rfind('/');
            const Index i = s->netlist()->find_instance(name.substr(0, slash));
            const auto &pins = s->cells()->leaves[i].cell->pg_pins;
            const auto at = std::ranges::find(pins, name.substr(slash + 1), &liberty::CompiledPgPin::name);
            const Index supply = s->pg_supply(i, static_cast<std::size_t>(at - pins.begin()));
            return supply == none ? "-" : std::string(s->name(supply));
        }
    };
}

TEST(Supplies, AreKeptUntilSomethingChanges)
{
    Kept k;
    const auto first = k.read();
    EXPECT_EQ(k.read(), first);
    {
        le::ext::WriteView view = k.ctx.write("mode");
        ASSERT_TRUE(view.create_sta_mode({.name = "m"}));
    }
    EXPECT_EQ(k.read(), first); // nothing they depend on
}

TEST(Supplies, FollowThePowerIntent)
{
    Kept k;
    ASSERT_EQ(k.pin("u_core/b1/VDD"), "VDD_SW");
    upf_lines(k.f, {"connect_supply_net VDD_AON -pins {u_core/b1/VDD}"});
    EXPECT_EQ(k.pin("u_core/b1/VDD"), "VDD_AON");
    ASSERT_TRUE(k.f.session.write().undo());
    EXPECT_EQ(k.pin("u_core/b1/VDD"), "VDD_SW");
    upf_lines(k.f, {"create_power_domain PD_NEW -elements {u_core/b1}", "set_domain_supply_net PD_NEW -primary_power_net VDD_CORE -primary_ground_net VSS"});
    EXPECT_EQ(k.pin("u_core/b1/VDD"), "VDD_CORE");
    {
        le::ext::WriteView view = k.ctx.write("delete");
        ASSERT_TRUE(view.delete_upf_power_intent(*upf::find_intent(view.root())));
    }
    EXPECT_EQ(k.pin("u_core/b1/VDD"), "-");
    ASSERT_TRUE(k.f.session.write().undo());
    EXPECT_EQ(k.pin("u_core/b1/VDD"), "VDD_CORE");
}

TEST(Supplies, AreTheSameInASavedDesign)
{
    Kept k;
    const std::vector<std::string> args{"-cells", "*"};
    const auto before = sta::report::supplies_command(k.ctx, *k.engine, args);
    ASSERT_TRUE(before) << before.error().text;
    const std::filesystem::path path = std::filesystem::temp_directory_path() / std::format("sta_supplies_{}.led", ::getpid());
    ASSERT_TRUE(k.f.session.write().write_db(path.string()));

    le::Session reopened;
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    const auto engine = sta::engine(ctx);
    EXPECT_FALSE(sta::report::supplies_command(ctx, *engine, args)); // no design yet
    {
        le::ext::WriteView view = reopened.write("reopen");
        const auto read = view.read_db(path.string());
        std::filesystem::remove(path);
        ASSERT_TRUE(read) << read.error();
        const std::vector<std::string> libs{(sta::test::liberty_data_dir / "sta_tt_0p9v_nldm.lib").string(), (sta::test::liberty_data_dir / "sta_tt_0p9v_mv.lib").string()};
        ASSERT_TRUE(liberty::load_libraries(view, liberty::build_files(libs), libs));
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_mvx"), "mvx"))));
    }
    const auto after = sta::report::supplies_command(ctx, *engine, args);
    ASSERT_TRUE(after) << after.error().text;
    EXPECT_EQ(*after, *before);
    EXPECT_NE(after->find("VDD_SW"), std::string::npos);
}

TEST(Supplies, FollowEachKindOfPowerIntentObject)
{
    // One command that changes only objects of the kind, and a pin it changes.
    struct Case
    {
        const char *line, *pin, *before, *after;
    };
    for (const Case &c : {Case{"set_retention ret -domain PD_CORE -update -retention_supply SS_CORE", "u_core/r1/VDDB", "VDD_AON", "VDD_SW"},
                          Case{"set_isolation iso -domain PD_CORE -isolation_supply SS_CORE -isolation_signal iso_en", "u_iso2/VDD", "VDD_AON", "VDD_SW"},
                          Case{"set_level_shifter ls -domain PD_CORE -input_supply SS_AON", "u_ls/VDDL", "VDD_SW", "VDD_AON"},
                          Case{"create_power_switch S2 -domain PD_AON -input_supply_port {i VDD_CORE} -output_supply_port {o VDD_AON} -instances {u_core/sw}", "u_core/sw/VVDD", "VDD_SW", "VDD_AON"},
                          Case{"create_power_domain P -elements {r_out}", "r_out/VDD", "VDD_AON", "P.primary.power"},
                          Case{"connect_supply_net VDD_CORE -pins {r_out/VDD}", "r_out/VDD", "VDD_AON", "VDD_CORE"}})
    {
        Kept k;
        ASSERT_EQ(k.pin(c.pin), c.before) << c.line;
        upf_lines(k.f, {c.line});
        EXPECT_EQ(k.pin(c.pin), c.after) << c.line;
        ASSERT_TRUE(k.f.session.write().undo());
        EXPECT_EQ(k.pin(c.pin), c.before) << c.line;
    }
}

TEST(Supplies, FollowSetsFunctionsNetsAndPorts)
{
    Kept k;
    upf_lines(k.f, {"create_power_domain P -elements {r_out}", "create_supply_set S2"});
    ASSERT_EQ(k.pin("r_out/VDD"), "P.primary.power");
    upf_lines(k.f, {"associate_supply_set S2 -handle P.primary"}); // a supply set
    EXPECT_TRUE(std::ranges::contains(k.read()->supplies()[k.read()->find("P.primary.power")].names, "S2.power"));
    upf_lines(k.f, {"create_supply_set S2 -update -function {power VDD_CORE}"}); // a function
    EXPECT_EQ(k.pin("r_out/VDD"), "VDD_CORE");
    ASSERT_EQ(k.read()->find("VDD_NEW"), none);
    upf_lines(k.f, {"create_supply_net VDD_NEW"});
    EXPECT_NE(k.read()->find("VDD_NEW"), none);
    upf_lines(k.f, {"create_supply_port P_NEW"});
    EXPECT_NE(k.read()->find("P_NEW"), none);
    // A port's attributes.
    const auto of_port = [&]
    {
        const auto s = k.read();
        const Index supply = s->rails(s->netlist()->find_port("d")).power;
        return std::string(s->name(supply));
    };
    ASSERT_EQ(of_port(), "VDD_AON");
    upf_lines(k.f, {"set_port_attributes -ports {d} -driver_supply SS_CORE"});
    EXPECT_EQ(of_port(), "VDD_SW");
}

TEST(Supplies, FollowTheNetlistAndItsCells)
{
    Kept k;
    ASSERT_EQ(k.pin("r_out/VDD"), "VDD_AON");
    {
        le::ext::WriteView view = k.ctx.write("connect");
        ASSERT_TRUE(view.create_net({.schematic = k.f.schematic, .name = "VDD_CORE"}));
        k.f.connect(view, "r_out", "VDD", "VDD_CORE");
    }
    EXPECT_EQ(k.pin("r_out/VDD"), "VDD_CORE");
    {
        // A net that has a supply's name no more.
        le::ext::WriteView view = k.ctx.write("rename");
        ASSERT_TRUE(view.update_net(view.root().get_net_by_name(k.f.schematic, "VDD_CORE"), {.name = "vdd_c"}));
    }
    EXPECT_EQ(k.pin("r_out/VDD"), "vdd_c");
    {
        le::ext::WriteView view = k.ctx.write("add");
        k.f.add(view, "u_new", "INV_X1", {{"A", "d"}});
    }
    EXPECT_EQ(k.pin("u_new/VDD"), "VDD_AON");
    // Another cell alike keeps the netlist, not the supplies.
    const auto before = k.read();
    k.f.swap("u_new", "INV_X2");
    const auto after = k.read();
    EXPECT_EQ(after->netlist(), before->netlist());
    EXPECT_NE(after, before);
    EXPECT_EQ(after->cells()->leaves[after->netlist()->find_instance("u_new")].cell->name, "INV_X2");
    EXPECT_EQ(k.pin("u_new/VDD"), "VDD_AON");
}

TEST(Supplies, Report)
{
    Kept k;
    const auto run = [&](const std::vector<std::string> &args) { return sta::report::supplies_command(k.ctx, *k.engine, args); };
    const auto all = run({});
    ASSERT_TRUE(all) << all.error().text;
    for (const char *part : {"PD_AON", "PD_CORE", "VDD_CORE by SW_CORE", "SS_CORE.power"})
        EXPECT_NE(all->find(part), std::string::npos) << part << "\n" << *all;
    const auto cells = run({"-cells", "u_core/r* u_ls"});
    ASSERT_TRUE(cells);
    for (const char *part : {"u_core/r1/VDDB", "u_ls/VDDL", "domain's primary supply"})
        EXPECT_NE(cells->find(part), std::string::npos) << part << "\n" << *cells;
    EXPECT_EQ(cells->find("r_out"), std::string::npos);
    const auto wrong = run({"-cells", "nope*"});
    ASSERT_FALSE(wrong);
    EXPECT_EQ(wrong.error().id, "STA-RPT-001");
}
