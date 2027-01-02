// The cell netlist reader and the matching of .subckt ports to Liberty pins
// (STA-080, plan §5.16.1).

#include <le/liberty.hpp>
#include "spice/cell_netlists.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <unistd.h>

using sta::spice::CellNetlists;
using sta::spice::CellPort;
using sta::spice::match_ports;
using sta::spice::Setup;
using sta::spice::Subckt;

namespace
{
    using Ports = std::vector<std::string>;

    CellNetlists parse(std::string_view text)
    {
        auto read = CellNetlists::parse(text, "cells.sp");
        EXPECT_TRUE(read) << (read ? "" : read.error().text);
        return read ? std::move(*read) : CellNetlists{};
    }

    std::string error(std::string_view text)
    {
        const auto read = CellNetlists::parse(text, "cells.sp");
        return read ? "" : read.error().id + " " + read.error().text;
    }

    // A directory of files, gone at the end.
    struct Files
    {
        std::filesystem::path directory = std::filesystem::temp_directory_path() /
                                          std::format("sta_spice_netlists_{}_{}", getpid(), ::testing::UnitTest::GetInstance()->current_test_info()->name());
        Files() { std::filesystem::create_directories(directory); }
        ~Files() { std::filesystem::remove_all(directory); }
        std::string add(const std::string &name, std::string_view text) const
        {
            const auto path = directory / name;
            std::filesystem::create_directories(path.parent_path());
            std::ofstream(path) << text;
            return path.string();
        }
    };

    le::liberty::CompiledPin pin(const std::string &name, le::LibertyPinDirection direction = le::LibertyPinDirection::INPUT)
    {
        le::liberty::CompiledPin p;
        p.name = name;
        p.direction = direction;
        return p;
    }

    // An inverter with an internal pin, and pg_pins if asked for.
    le::liberty::CompiledCell inverter(bool rails = true)
    {
        le::liberty::CompiledCell cell;
        cell.name = "INV_X1";
        cell.pins = {pin("A"), pin("Y", le::LibertyPinDirection::OUTPUT), pin("IQ", le::LibertyPinDirection::INTERNAL)};
        if (rails)
            for (const char *name : {"VPWR", "VGND"})
            {
                le::liberty::CompiledPgPin p;
                p.name = name;
                cell.pg_pins.push_back(p);
            }
        return cell;
    }

    std::vector<CellPort> matched(const le::liberty::CompiledCell &cell, const Ports &ports, const Setup &setup = {})
    {
        auto out = match_ports(cell, Subckt{"INV_X1", ports, "cells.sp", 3}, setup);
        EXPECT_TRUE(out) << (out ? "" : out.error().text);
        return out.value_or(std::vector<CellPort>{});
    }
    std::string mismatch(const le::liberty::CompiledCell &cell, const Ports &ports, const Setup &setup = {})
    {
        const auto out = match_ports(cell, Subckt{"INV_X1", ports, "cells.sp", 3}, setup);
        return out ? "" : out.error().id + " " + out.error().text;
    }

    constexpr auto pin_port = CellPort::Kind::pin;
    constexpr auto pg_port = CellPort::Kind::pg_pin;
    constexpr auto supply_port = CellPort::Kind::supply;
}

TEST(SpiceNetlists, PortsInOrderAcrossContinuationsAndComments)
{
    const auto cells = parse(R"(* a library's cells
.subckt INV_X1 A Y ; the signals
* a comment, and an empty line, inside the statement

+ VPWR $ the supplies
  + VGND
M1 Y A VGND VGND nfet w=1
+ l=2
.ends INV_X1
.SUBCKT nand2_x1 A$1 B Y vdd vss W=1u L = 2
.ENDS
.subckt spaced A B w = 1
.ends
.subckt params A B PARAMS: w=1
.ends
.subckt none
.ends)");
    ASSERT_EQ(cells.subckts().size(), 5u);
    const Subckt *inv = cells.find("inv_x1");
    ASSERT_TRUE(inv);
    EXPECT_EQ(inv->name, "INV_X1");
    EXPECT_EQ(inv->ports, (Ports{"A", "Y", "VPWR", "VGND"}));
    EXPECT_EQ(inv->file, "cells.sp");
    EXPECT_EQ(inv->line, 2);
    ASSERT_TRUE(cells.find("NAND2_X1"));
    EXPECT_EQ(cells.find("NAND2_X1")->ports, (Ports{"A$1", "B", "Y", "vdd", "vss"}));
    EXPECT_EQ(cells.find("spaced")->ports, (Ports{"A", "B"}));
    EXPECT_EQ(cells.find("params")->ports, (Ports{"A", "B"}));
    EXPECT_TRUE(cells.find("none")->ports.empty());
    EXPECT_FALSE(cells.find("INV_X2"));
}

TEST(SpiceNetlists, WindowsLineEndsAndNoLastNewline)
{
    const auto cells = parse(".subckt INV A\r\n+ Y\r\n.ends\r\n.subckt BUF A Y\r\n.ends");
    ASSERT_EQ(cells.subckts().size(), 2u);
    EXPECT_EQ(cells.find("INV")->ports, (Ports{"A", "Y"}));
    EXPECT_EQ(cells.find("BUF")->ports, (Ports{"A", "Y"}));
}

TEST(SpiceNetlists, ASubcktInsideAnotherIsItsOwn)
{
    const auto cells = parse(".subckt top A Y\n.subckt inner a b c\n.ends inner\nX1 A Y Y inner\n.ends top\n");
    ASSERT_EQ(cells.subckts().size(), 1u);
    EXPECT_EQ(cells.find("top")->ports, (Ports{"A", "Y"}));
    EXPECT_FALSE(cells.find("inner"));
}

TEST(SpiceNetlists, MalformedNetlistsSayWhere)
{
    EXPECT_EQ(error("\n.subckt\n"), "STA-SPC-005 cells.sp:2: .subckt without a name");
    EXPECT_EQ(error(".subckt a b\n.ends\n.ends\n"), "STA-SPC-005 cells.sp:3: .ends without a .subckt");
    EXPECT_EQ(error("*\n.subckt a b\nR1 b 0 1\n"), "STA-SPC-005 cells.sp:2: .subckt a has no .ends");
    EXPECT_EQ(error(".include\n"), "STA-SPC-005 cells.sp:1: .include without a file");
}

// Libraries often give a cell in several views: the same ports are fine.
TEST(SpiceNetlists, TheSameCellTwiceNeedsTheSamePorts)
{
    EXPECT_EQ(parse(".subckt a x Y\n.ends\n.subckt A X y\n.ends\n").subckts().size(), 1u);
    EXPECT_EQ(error(".subckt a x y\n.ends\n.subckt A y x\n.ends\n"), "STA-SPC-005 cells.sp:3: .subckt A has other ports than at cells.sp:1");
}

TEST(SpiceNetlists, FollowsIncludesFromTheFileThatHasThem)
{
    const Files files;
    files.add("cells/inv.spice", ".subckt INV A Y\n.ends\n");
    files.add("cells/all.spice", ".include 'inv.spice'\n.inc \"../nand.spice\"\n");
    files.add("nand.spice", ".subckt NAND A B Y\n.ends\n");
    const std::string top = files.add("top.spice", ".include cells/all.spice\n.lib models.lib tt\n");
    const std::string more = files.add("more.spice", ".include nand.spice\n.subckt BUF A Y\n.ends\n");
    const auto cells = CellNetlists::read(std::vector{top, more});
    ASSERT_TRUE(cells) << cells.error().text;
    EXPECT_EQ(cells->subckts().size(), 3u) << "nand.spice is read twice, which is allowed";
    ASSERT_TRUE(cells->find("INV") && cells->find("NAND") && cells->find("BUF"));
    EXPECT_EQ(std::filesystem::path(cells->find("INV")->file).filename(), "inv.spice");
}

TEST(SpiceNetlists, FilesThatCantBeRead)
{
    const Files files;
    const std::string missing = files.add("missing.spice", "*\n.include gone.spice\n");
    const std::string loop = files.add("loop.spice", ".include ./loop.spice\n");
    const std::string a = files.add("a.spice", ".include b.spice\n");
    files.add("b.spice", ".include a.spice\n");
    const auto message = [](const std::string &file)
    {
        const auto read = CellNetlists::read(std::vector{file});
        return read ? "" : read.error().id + " " + read.error().text;
    };
    EXPECT_EQ(message(missing), std::format("STA-SPC-004 can't read the netlist {}, included at {}:2", (files.directory / "gone.spice").string(), missing));
    EXPECT_EQ(message(files.directory.string()), "STA-SPC-004 can't read the netlist " + files.directory.string());
    EXPECT_TRUE(message(loop).ends_with("loop.spice includes itself")) << message(loop);
    EXPECT_TRUE(message(a).ends_with("a.spice includes itself")) << message(a);
}

TEST(SpiceMatch, ByNameWhateverTheCase)
{
    EXPECT_EQ(matched(inverter(), {"y", "a", "vgnd", "vpwr"}), (std::vector<CellPort>{{pin_port, 1, {}}, {pin_port, 0, {}}, {pg_port, 1, {}}, {pg_port, 0, {}}}));
    // A netlist may tie a well itself; it can't leave out a signal.
    EXPECT_EQ(matched(inverter(), {"A", "Y", "VPWR"}).size(), 3u);
    EXPECT_EQ(mismatch(inverter(), {"A", "VPWR", "VGND"}), "STA-SPC-006 cell INV_X1 and its .subckt at cells.sp:3 don't match: no port is pin Y");
}

TEST(SpiceMatch, PinMapsComeBeforeNames)
{
    sta::spice::Setup setup;
    setup.pin_maps["INV_X1"] = {{"A", "Y"}, {"Y", "A"}, {"VPWR", "vdd!"}};
    EXPECT_EQ(matched(inverter(), {"A", "Y", "VDD!", "VGND"}, setup), (std::vector<CellPort>{{pin_port, 1, {}}, {pin_port, 0, {}}, {pg_port, 0, {}}, {pg_port, 1, {}}}));

    setup.pin_maps = {{"INV_X2", {{"A", "in"}}}}; // another cell's
    EXPECT_EQ(matched(inverter(), {"A", "Y", "VPWR", "VGND"}, setup).size(), 4u);

    setup.pin_maps = {{"INV_X1", {{"B", "in"}}}};
    EXPECT_NE(mismatch(inverter(), {"A", "Y"}, setup).find("the setup maps pin B, which the cell doesn't have"), std::string::npos);
    setup.pin_maps = {{"INV_X1", {{"A", "y"}}}};
    EXPECT_NE(mismatch(inverter(), {"A", "Y"}, setup).find("two of its pins are port "), std::string::npos);
}

// Some libraries' cells have no pg_pins, so their supply ports are known only
// from the setup.
TEST(SpiceMatch, SupplyNodesForALibraryWithoutPgPins)
{
    sta::spice::Setup setup;
    EXPECT_NE(mismatch(inverter(false), {"Y", "A", "VDD", "VSS"}, setup).find("port VDD is no pin of the cell"), std::string::npos);
    setup.supply_nodes = {{"VCORE", "vdd"}, {"GND", "vss"}};
    EXPECT_EQ(matched(inverter(false), {"Y", "A", "VDD", "VSS"}, setup),
              (std::vector<CellPort>{{pin_port, 1, {}}, {pin_port, 0, {}}, {supply_port, -1, "VCORE"}, {supply_port, -1, "GND"}}));
    setup.supply_nodes["VIO"] = "VDD";
    EXPECT_NE(mismatch(inverter(false), {"Y", "A", "VDD", "VSS"}, setup).find("port VDD is the node of both supply VCORE and VIO"), std::string::npos);
    EXPECT_EQ(matched(inverter(false), {"Y", "A", "VSS"}, setup).size(), 3u) << "it matters only for a cell that has the port";
}

TEST(SpiceMatch, ThePortOfAnInternalPinIsUnknown)
{
    EXPECT_NE(mismatch(inverter(), {"A", "Y", "IQ"}).find("port IQ is no pin of the cell"), std::string::npos);
    EXPECT_NE(mismatch(inverter(), {"A", "Y", "A"}).find("port A is no pin of the cell or is there twice"), std::string::npos);
}

// Every cell of the open PDKs that tools/fetch_pdk.sh has fetched. IHP's Liberty has
// no pg_pins, and GF180MCU's leaves out one cell's wells.
TEST(SpiceMatch, TheOpenPdksCells)
{
    const char *directory = std::getenv("STA_PDK_DIR");
    if (!directory)
        GTEST_SKIP() << "STA_PDK_DIR isn't set";
    struct Pdk
    {
        std::string cells, library, netlist, cdl;
        std::map<std::string, std::string> supplies;
    };
    const std::vector<Pdk> pdks{
        {"sky130/sky130A/libs.ref/sky130_fd_sc_hd", "sky130_fd_sc_hd__tt_025C_1v80.lib", "sky130_fd_sc_hd.spice", "sky130_fd_sc_hd.cdl", {}},
        {"gf180mcu/gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0", "gf180mcu_fd_sc_mcu7t5v0__tt_025C_5v00.lib", "gf180mcu_fd_sc_mcu7t5v0.spice", "gf180mcu_fd_sc_mcu7t5v0.cdl", {{"VDD", "VNW"}, {"VSS", "VPW"}}},
        {"ihp-sg13g2/ihp-sg13g2/libs.ref/sg13g2_stdcell", "sg13g2_stdcell_typ_1p20V_25C.lib", "sg13g2_stdcell.spice", "sg13g2_stdcell.cdl", {{"VDD", "VDD"}, {"VSS", "VSS"}}},
    };
    int found = 0;
    for (const Pdk &pdk : pdks)
    {
        const std::filesystem::path cells = std::filesystem::path(directory) / pdk.cells;
        if (!std::filesystem::exists(cells))
            continue;
        ++found;
        SCOPED_TRACE(pdk.library);
        le::ext::register_all();
        le::Session session;
        const std::vector<std::string> files{(cells / "lib" / pdk.library).string()};
        le::ext::WriteView view = session.write("read");
        ASSERT_TRUE(le::liberty::load_libraries(view, le::liberty::build_files(files), files));
        const auto libraries = le::liberty::CompiledLibraries::compile(view.root(), nullptr, true);
        ASSERT_EQ(libraries->libraries().size(), 1u);
        sta::spice::Setup setup;
        setup.supply_nodes = pdk.supplies;
        for (const std::filesystem::path &netlist : {cells / "spice" / pdk.netlist, cells / "cdl" / pdk.cdl})
        {
            const auto read = CellNetlists::read(std::vector{netlist.string()});
            ASSERT_TRUE(read) << read.error().text;
            std::size_t matching = 0;
            const auto &all = libraries->libraries().front()->cells();
            for (const le::liberty::CompiledCell &cell : all)
            {
                const Subckt *subckt = read->find(cell.name);
                EXPECT_TRUE(subckt) << netlist << " has no " << cell.name;
                if (!subckt)
                    continue;
                const auto ports = match_ports(cell, *subckt, setup);
                EXPECT_TRUE(ports) << ports.error().text;
                matching += ports.has_value();
            }
            EXPECT_GT(matching, 50u);
            std::cout << netlist.filename().string() << ": " << matching << " of " << all.size() << " cells\n";
        }
    }
    if (!found)
        GTEST_SKIP() << "no PDK in " << directory;
}
