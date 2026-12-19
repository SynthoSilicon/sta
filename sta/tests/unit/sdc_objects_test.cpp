// SDC objects (STA-031, plan §5.4.3): get_* commands and their options,
// -of_objects, all_*, attributes, the -filter grammar and the collection
// commands, run through the command table on the hier fixture.

#include "design_fixture.hpp"
#include "engine/engine.hpp"
#include "model/mode.hpp"
#include "sdc/command_table.hpp"
#include "sdc/objects.hpp"
#include "util/tcl_list.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace
{
    struct Fixture : sta::test::DesignFixture
    {
        std::shared_ptr<const sta::netlist::FlatNetlist> netlist;
        le::StaModeId mode;
        sta::util::MessageLog log;

        explicit Fixture(const std::string &design = "hier", const std::string &text = {}) : DesignFixture(design, text)
        {
            netlist = *link();
            le::ext::WriteView view = session.write("mode");
            mode = *sta::model::ensure_mode(view, "default");
        }

        // Runs a command, first substituting nested [get_...] / [all_...]
        // commands as Tcl would (these tests run without Tcl).
        sta::Result<std::string> run(std::string_view text)
        {
            std::string cmdline(text);
            for (std::size_t open = cmdline.find('['); open != std::string::npos; open = cmdline.find('[', open + 1))
            {
                const std::string_view rest = std::string_view(cmdline).substr(open + 1);
                if (!rest.starts_with("get_") && !rest.starts_with("all_"))
                    continue;
                const std::size_t close = cmdline.find(']', open);
                auto inner = run(cmdline.substr(open + 1, close - open - 1));
                if (!inner)
                    return inner;
                cmdline.replace(open, close - open + 1, "{" + *inner + "}");
            }
            return run_one(cmdline);
        }

        sta::Result<std::string> run_one(std::string_view cmdline)
        {
            le::ext::WriteView view = session.write(std::string(cmdline));
            sta::sdc::SdcContext context(view, mode, netlist, &log);
            context.set_libraries(libraries);
            auto result = sta::sdc::exec(sta::sdc::sdc_commands(), context, cmdline);
            if (!result)
                view.fail();
            return result;
        }

        // The command's result as a sorted list of object names.
        std::vector<std::string> names(std::string_view cmdline)
        {
            auto result = run(cmdline);
            EXPECT_TRUE(result) << cmdline << ": " << (result ? "" : result.error().text);
            if (!result)
                return {};
            auto named = run(std::format("get_object_name {{{}}}", *result));
            EXPECT_TRUE(named) << (named ? "" : named.error().text);
            auto list = *sta::util::split_tcl_list(named ? *named : "");
            std::ranges::sort(list);
            return list;
        }

        std::uint64_t warnings(std::string_view id) const
        {
            for (const auto &entry : log.counts())
                if (entry.id == id)
                    return entry.count;
            return 0;
        }
    };

    using Names = std::vector<std::string>;
}

TEST(SdcObjects, GetCellsPatterns)
{
    Fixture f;
    // A pattern is a path from the current instance; a glob stays on its level.
    EXPECT_EQ(f.names("get_cells"), (Names{"u_mid1", "u_mid2", "u_out"}));
    EXPECT_EQ(f.names("get_cells u_mid*"), (Names{"u_mid1", "u_mid2"}));
    EXPECT_EQ(f.names("get_cells u_mid1/*"), (Names{"u_mid1/u_buf", "u_mid1/u_leaf"}));
    EXPECT_EQ(f.names("get_cells u_mid2/u_leaf/u_ff"), (Names{"u_mid2/u_leaf/u_ff"}));
    EXPECT_EQ(f.names("get_cells {u_out u_mid1}"), (Names{"u_mid1", "u_out"}));
    // -hierarchical: against every level.
    EXPECT_EQ(f.names("get_cells -hierarchical u_ff"), (Names{"u_mid1/u_leaf/u_ff", "u_mid2/u_leaf/u_ff"}));
    EXPECT_EQ(f.names("get_cells -hier *").size(), 11u);
    EXPECT_EQ(f.names("get_cells -hier u_leaf/u_*"),
              (Names{"u_mid1/u_leaf/u_ff", "u_mid1/u_leaf/u_inv", "u_mid2/u_leaf/u_ff", "u_mid2/u_leaf/u_inv"}));
    // -regexp is anchored and may cross levels; -nocase; -exact.
    EXPECT_EQ(f.names("get_cells -regexp {u_mid[12]/u_buf}"), (Names{"u_mid1/u_buf", "u_mid2/u_buf"}));
    EXPECT_EQ(f.names("get_cells -nocase U_OUT"), (Names{"u_out"}));
    EXPECT_EQ(f.names("get_cells -exact u_*"), Names{});
    // The current instance and the hierarchy separator.
    ASSERT_TRUE(f.run("current_instance u_mid1"));
    EXPECT_EQ(f.names("get_cells *"), (Names{"u_mid1/u_buf", "u_mid1/u_leaf"}));
    EXPECT_EQ(f.names("get_cells /u_out"), (Names{"u_out"}));
    ASSERT_TRUE(f.run("current_instance"));
    EXPECT_EQ(f.names("get_cells -hsc @ u_mid1@u_buf"), (Names{"u_mid1/u_buf"}));
    ASSERT_TRUE(f.run("set_hierarchy_separator ."));
    EXPECT_EQ(f.names("get_cells u_mid1.u_leaf.*"), (Names{"u_mid1.u_leaf.u_ff", "u_mid1.u_leaf.u_inv"}));
    // Nothing matched warns, unless -quiet.
    EXPECT_EQ(*f.run("get_cells nope"), "");
    EXPECT_EQ(f.warnings("STA-SDC-028"), 2u);  // -exact u_* above, and nope
    EXPECT_EQ(*f.run("get_cells -quiet nope"), "");
    EXPECT_EQ(f.warnings("STA-SDC-028"), 2u);
    EXPECT_EQ(f.run("get_cells -regexp -exact x").error().id, "STA-SDC-007");
    EXPECT_EQ(f.run("get_cells -of [list pin:u_out/A] u_out").error().id, "STA-SDC-007");
}

TEST(SdcObjects, PinsPortsNets)
{
    Fixture f;
    EXPECT_EQ(f.names("get_pins u_out/*"), (Names{"u_out/A", "u_out/Z"}));
    // Hierarchical pins too, unless -leaf.
    EXPECT_EQ(f.names("get_pins u_mid1/*"), (Names{"u_mid1/clk", "u_mid1/d", "u_mid1/q"}));
    EXPECT_EQ(f.names("get_pins -leaf u_mid1/*"), Names{});
    EXPECT_EQ(f.names("get_pins -hier */CK"), (Names{"u_mid1/u_leaf/u_ff/CK", "u_mid2/u_leaf/u_ff/CK"}));
    EXPECT_EQ(f.names("get_ports"), (Names{"clk", "d", "q1", "q2"}));
    EXPECT_EQ(f.names("get_ports q*"), (Names{"q1", "q2"}));
    EXPECT_EQ(f.names("get_nets m1"), (Names{"m1"}));
    EXPECT_EQ(f.names("get_nets u_mid1/*"), (Names{"u_mid1/clk", "u_mid1/d", "u_mid1/n1", "u_mid1/q"}));
    EXPECT_EQ(f.names("get_nets -hier n1"), (Names{"u_mid1/n1", "u_mid1/u_leaf/n1", "u_mid2/n1", "u_mid2/u_leaf/n1"}));
    // Tokens resolve with LE.
    const std::string token = *f.run("get_pins u_mid2/u_leaf/u_ff/CK");
    le::ext::ReadView view = f.session.read();
    auto resolved = view.resolve_occurrence_token(token);
    ASSERT_TRUE(resolved) << token;
    EXPECT_EQ(view.format_token(resolved->id, resolved->occurrence), token);
}

TEST(SdcObjects, OfObjects)
{
    Fixture f;
    EXPECT_EQ(f.names("get_pins -of [get_cells u_out]"), (Names{"u_out/A", "u_out/Z"}));
    EXPECT_EQ(f.names("get_pins -of [get_cells u_mid1]"), (Names{"u_mid1/clk", "u_mid1/d", "u_mid1/q"}));
    EXPECT_EQ(f.names("get_cells -of [get_pins u_out/A]"), (Names{"u_out"}));
    EXPECT_EQ(f.names("get_nets -of [get_pins u_out/A]"), (Names{"m1"}));
    EXPECT_EQ(f.names("get_nets -of [get_pins u_mid1/u_leaf/u_ff/D]"), (Names{"u_mid1/u_leaf/n1"}));
    EXPECT_EQ(f.names("get_ports -of [get_nets m1]"), Names{});
    EXPECT_EQ(f.names("get_ports -of [get_nets clk]"), (Names{"clk"}));
    EXPECT_EQ(f.names("get_cells -of [get_nets m1]"), (Names{"u_mid1/u_buf", "u_mid2/u_leaf/u_inv", "u_out"}));
    // Bare names work as -of objects, and a wrong class is refused.
    EXPECT_EQ(f.names("get_pins -of u_out"), (Names{"u_out/A", "u_out/Z"}));
    EXPECT_EQ(f.run("get_ports -of [get_cells u_out]").error().id, "STA-SDC-027");
    EXPECT_EQ(f.names("get_lib_cells -of [get_cells -hier u_ff]"), (Names{"sta_tt_0p9v/DFF_X1"}));
    EXPECT_EQ(f.names("get_lib_pins -of [get_pins u_out/Z]"), (Names{"sta_tt_0p9v/INV_X1/Z"}));
}

TEST(SdcObjects, LibrariesAndAll)
{
    Fixture f;
    EXPECT_EQ(f.names("get_libs"), (Names{"sta_tt_0p9v"}));
    EXPECT_EQ(f.names("get_lib_cells sta_tt_0p9v/DFF*"), (Names{"sta_tt_0p9v/DFFR_X1", "sta_tt_0p9v/DFF_X1"}));
    EXPECT_EQ(f.names("get_lib_cells INV_X1"), (Names{"sta_tt_0p9v/INV_X1"}));  // any library
    EXPECT_EQ(f.names("get_lib_pins DFFR_X1/*N"), (Names{"sta_tt_0p9v/DFFR_X1/RN"}));
    EXPECT_EQ(f.names("all_inputs"), (Names{"clk", "d"}));
    EXPECT_EQ(f.names("all_outputs"), (Names{"q1", "q2"}));
    EXPECT_EQ(f.names("all_registers"), (Names{"u_mid1/u_leaf/u_ff", "u_mid2/u_leaf/u_ff"}));
    EXPECT_EQ(f.names("all_registers -clock_pins"), (Names{"u_mid1/u_leaf/u_ff/CK", "u_mid2/u_leaf/u_ff/CK"}));
    EXPECT_EQ(f.names("all_registers -data_pins"), (Names{"u_mid1/u_leaf/u_ff/D", "u_mid2/u_leaf/u_ff/D"}));
    EXPECT_EQ(f.names("all_registers -output_pins"), (Names{"u_mid1/u_leaf/u_ff/Q", "u_mid2/u_leaf/u_ff/Q"}));
    EXPECT_EQ(f.names("all_registers -level_sensitive"), Names{});
    EXPECT_EQ(f.names("all_registers -edge_triggered").size(), 2u);
}

TEST(SdcObjects, RegisterPinRoles)
{
    Fixture f("regs", R"(module regs (clk, rn, d, q1, q2, g);
  input clk, rn, d, g;
  output q1, q2;
  DFFR_X1 r1 (.D(d), .CK(clk), .RN(rn), .Q(q1));
  LATCH_X1 l1 (.D(d), .G(g), .Q(q2));
endmodule
)");
    EXPECT_EQ(f.names("all_registers"), (Names{"l1", "r1"}));
    EXPECT_EQ(f.names("all_registers -async_pins"), (Names{"r1/RN"}));
    EXPECT_EQ(f.names("all_registers -level_sensitive"), (Names{"l1"}));
    EXPECT_EQ(f.names("all_registers -edge_triggered -data_pins"), (Names{"r1/D"}));
    EXPECT_EQ(f.names("all_registers -level_sensitive -clock_pins"), (Names{"l1/G"}));
}

TEST(SdcObjects, AttributesAndFilters)
{
    Fixture f;
    EXPECT_EQ(*f.run("get_attribute [get_cells u_out] ref_name"), "INV_X1");
    EXPECT_EQ(*f.run("get_attribute [get_cells u_mid1] ref_name"), "mid");
    EXPECT_EQ(*f.run("get_attribute u_mid1 is_hierarchical"), "true");
    EXPECT_EQ(*f.run("get_attribute [get_cells -hier u_ff] area"), "4.5 4.5");
    EXPECT_EQ(*f.run("get_attribute [get_pins u_out/Z] direction"), "out");
    EXPECT_EQ(*f.run("get_attribute [get_ports clk] is_port"), "true");
    EXPECT_EQ(*f.run("get_attribute [get_pins u_mid1/u_leaf/u_ff/CK] is_clock"), "true");
    EXPECT_EQ(*f.run("get_attribute [get_pins u_out/A] net_name"), "m1");
    EXPECT_EQ(*f.run("get_attribute [get_lib_cells DFF_X1] is_register"), "true");
    EXPECT_EQ(f.run("get_attribute [get_nets m1] area").error().id, "STA-SDC-026");
    EXPECT_EQ(*f.run("get_attribute -quiet [get_nets m1] area"), "");

    EXPECT_EQ(f.names("get_cells -hier * -filter {is_sequential == true}"), (Names{"u_mid1/u_leaf/u_ff", "u_mid2/u_leaf/u_ff"}));
    EXPECT_EQ(f.names("get_cells -hier * -filter {ref_name =~ INV* && !(full_name =~ u_mid1/*)}"), (Names{"u_mid2/u_leaf/u_inv", "u_out"}));
    EXPECT_EQ(f.names("get_cells -hier * -filter {area >= 4.5 || is_hierarchical == false && ref_name == BUF_X1}").size(), 4u);
    EXPECT_EQ(f.run("get_cells -hier * -filter {@is_hierarchical}").error().id, "STA-SDC-022");
    EXPECT_EQ(f.run("get_cells -filter {direction == in}").error().id, "STA-SDC-026");
}

TEST(SdcObjects, FilterGrammar)
{
    using sta::sdc::AttrValue;
    using sta::sdc::Filter;
    auto reader = [](std::string_view name) -> sta::Result<std::optional<AttrValue>> {
        if (name == "n")
            return std::optional<AttrValue>(2.5);
        if (name == "s")
            return std::optional<AttrValue>(std::string("abc"));
        if (name == "b")
            return std::optional<AttrValue>(true);
        if (name == "none")
            return std::optional<AttrValue>();
        return sta::fail("STA-SDC-026", "no such attribute");
    };
    auto eval = [&](std::string_view text) {
        auto filter = Filter::parse(text);
        EXPECT_TRUE(filter) << text << ": " << (filter ? "" : filter.error().text);
        auto result = filter->matches(reader);
        EXPECT_TRUE(result) << text;
        return result.value_or(false);
    };
    EXPECT_TRUE(eval("n > 2"));
    EXPECT_TRUE(eval("n <= 2.5 && n >= 2.5 && n != 3"));
    EXPECT_TRUE(eval("s == abc && s =~ a* && s !~ b*"));
    EXPECT_TRUE(eval("s == \"abc\""));
    EXPECT_TRUE(eval("b == true && b != 0 && @b == 1 && .b == TRUE"));
    EXPECT_TRUE(eval("!(n < 1) && !b == false"));
    EXPECT_TRUE(eval("n < 1 || s == abc && b == true"));     // && binds tighter
    EXPECT_FALSE(eval("(n < 1 || s == abc) && b == false"));
    EXPECT_FALSE(eval("none == x"));
    EXPECT_TRUE(eval("none != x"));
    for (std::string_view bad : {"", "n >", "n = 2", "(n > 1", "n > 1 junk", "> 1", "s == \"abc", "n > 1 &&"})
    {
        auto filter = Filter::parse(bad);
        EXPECT_FALSE(filter) << bad;
        if (!filter)
            EXPECT_EQ(filter.error().id, "STA-SDC-022");
    }
    EXPECT_EQ(Filter::parse("n > abc")->matches(reader).error().id, "STA-SDC-022");
    EXPECT_EQ(Filter::parse("b < true")->matches(reader).error().id, "STA-SDC-022");
    EXPECT_EQ(Filter::parse("zz == 1")->matches(reader).error().id, "STA-SDC-026");
}

TEST(SdcObjects, Collections)
{
    Fixture f;
    const std::string cells = *f.run("get_cells u_mid*");
    EXPECT_EQ(*f.run(std::format("get_object_name {{{}}}", cells)), "u_mid1 u_mid2");
    EXPECT_EQ(*f.run(std::format("query_objects {{{}}}", cells)), "u_mid1 u_mid2");
    EXPECT_EQ(f.names(std::format("filter_collection {{{}}} {{full_name =~ *2}}", cells)), (Names{"u_mid2"}));
    EXPECT_EQ(f.run("get_object_name nothing_named_this").error().id, "STA-SDC-025");
}

TEST(SdcObjects, ImplicitObjects)
{
    Fixture f;
    le::ext::WriteView view = f.session.write("implicit");
    sta::sdc::SdcContext context(view, f.mode, f.netlist, &f.log);
    using K = sta::sdc::ObjectKind;
    // Ports, then pins, cells, nets: `clk` is a port and a net.
    auto found = sta::sdc::objects(context, {"clk"}, {K::port, K::net});
    ASSERT_TRUE(found);
    ASSERT_EQ(found->size(), 1u);
    EXPECT_EQ(found->front().kind, K::port);
    EXPECT_EQ(f.warnings("STA-SDC-024"), 1u);
    found = sta::sdc::objects(context, {"clk"}, {K::net});
    ASSERT_TRUE(found);
    EXPECT_EQ(found->front().kind, K::net);
    found = sta::sdc::objects(context, {"u_out/A", "u_mid1"}, {K::pin, K::cell});
    ASSERT_TRUE(found);
    EXPECT_EQ((*found)[0].kind, K::pin);
    EXPECT_EQ((*found)[1].kind, K::hier_cell);
    EXPECT_EQ(sta::sdc::objects(context, {"nope"}, {K::pin}).error().id, "STA-SDC-025");
    EXPECT_TRUE(sta::sdc::objects(context, {"nope"}, {K::pin}, true)->empty());
    // Tokens round-trip.
    const auto refs = sta::sdc::objects(context, {"u_out/A", "u_mid1", "clk", "m1", "u_mid1/u_leaf/u_ff", "u_mid1/q"}, {K::pin, K::cell, K::port, K::net});
    ASSERT_TRUE(refs);
    ASSERT_EQ(refs->size(), 6u);
    for (const auto &ref : *refs)
    {
        auto back = sta::sdc::resolve(context, sta::sdc::token(context, ref));
        ASSERT_TRUE(back) << sta::sdc::token(context, ref);
        EXPECT_EQ(*back, ref) << sta::sdc::token(context, ref);
    }
}

TEST(SdcObjects, NoDesign)
{
    le::ext::register_all();
    le::Session session;
    le::ext::WriteView view = session.write("none");
    auto mode = *sta::model::ensure_mode(view, "default");
    sta::sdc::SdcContext context(view, mode, nullptr);
    EXPECT_EQ(sta::sdc::exec(sta::sdc::sdc_commands(), context, std::string_view("get_cells")).error().id, "STA-SDC-021");
    EXPECT_EQ(sta::sdc::exec(sta::sdc::sdc_commands(), context, std::string_view("get_libs")).error().id, "STA-SDC-021");
}

// Plan §5.4.3: exact names are hashed lookups. AES_1 (ISPD22) with
// Nangate45, cell stubs written from the library (STA_BENCH_DATA, not in CI).
TEST(SdcObjects, BenchExactLookups)
{
    const char *data = std::getenv("STA_BENCH_DATA");
    if (!data)
        GTEST_SKIP() << "STA_BENCH_DATA not set";
    const std::filesystem::path root(data);
    const auto lib = root / "__Nangate" / "NangateOpenCellLibrary_typical_ccs.lib";
    const auto design = root / "AES_1" / "design_original.v";
    if (!std::filesystem::exists(lib) || !std::filesystem::exists(design))
        GTEST_SKIP() << "AES_1 or Nangate45 not found";

    le::ext::register_all();
    le::Session session;
    sta::util::Executor executor(1);
    const auto stubs = std::filesystem::temp_directory_path() / std::format("sta_bench_stubs_{}.v", getpid());
    std::shared_ptr<const sta::liberty::CompiledLibraries> libraries;
    le::StaModeId mode;
    {
        le::ext::WriteView view = session.write("setup");
        auto builds = sta::liberty::build_files(executor, {lib.string()});
        ASSERT_TRUE(sta::liberty::load_libraries(view, std::move(builds), {lib.string()}));
        libraries = sta::liberty::CompiledLibraries::compile(view.root(), nullptr, true);
        std::ofstream out(stubs);
        for (const auto &cell : libraries->libraries()[0]->cells())
        {
            std::vector<std::string> names;
            std::string body;
            for (const auto &pin : cell.pins)
            {
                names.push_back(pin.name);
                body += std::format("  {} {};\n", pin.direction == le::StaPinDirection::OUTPUT ? "output" : "input", pin.name);
            }
            std::string list;
            for (std::size_t i = 0; i < names.size(); ++i)
                list += (i ? ", " : "") + names[i];
            out << std::format("module {} ({});\n{}endmodule\n", cell.name, list, body);
        }
        out.close();
        const std::vector<std::string> files{stubs.string(), design.string()};
        auto read = view.read_verilog(files, true, "d_aes");
        ASSERT_TRUE(read) << read.error();
        (void)view.link_unresolved_instances();
        const le::DesignId top = view.root().get_design_by_name(view.root().get_library_by_name("d_aes"), "aes");
        ASSERT_TRUE(view.set_current_schematic(view.root().get_design_schematic(top)));
        mode = *sta::model::ensure_mode(view, "default");
    }
    std::filesystem::remove(stubs);
    std::shared_ptr<const sta::netlist::FlatNetlist> netlist;
    {
        le::ext::ReadView view = session.read();
        auto linked = sta::netlist::FlatNetlist::link(view.root(), libraries, {.top = view.root().get_design_by_name(view.root().get_library_by_name("d_aes"), "aes")});
        ASSERT_TRUE(linked) << linked.error().text;
        netlist = *linked;
    }
    le::ext::WriteView view = session.write("bench");
    sta::sdc::SdcContext context(view, mode, netlist);
    std::vector<std::string> commands;
    for (std::size_t i = 0; i < netlist->instances().size(); i += 7)
        commands.push_back("get_cells " + netlist->instances()[i].name);
    for (int bit = 0; bit < 32; ++bit)
        commands.push_back(std::format("get_ports {{write_data[{}]}}", bit));
    const auto start = std::chrono::steady_clock::now();
    std::size_t found = 0;
    for (const std::string &command : commands)
        if (auto result = sta::sdc::exec(sta::sdc::sdc_commands(), context, std::string_view(command)); result && !result->empty())
            ++found;
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(found, commands.size());
    const double per_lookup_us = seconds / static_cast<double>(commands.size()) * 1e6;
    std::printf("AES_1: %zu instances, %zu exact lookups, %.2f us each\n", netlist->instances().size(), commands.size(), per_lookup_us);
    EXPECT_LT(per_lookup_us, 200.0);
}
