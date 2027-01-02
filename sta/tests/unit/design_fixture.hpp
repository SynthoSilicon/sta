#pragma once
// A session with the synthetic NLDM library (and any extra Liberty texts) and
// one design read from a fixture or from Verilog text with cells.v, for the
// netlist and graph tests.

#include <le/liberty.hpp>
#include "netlist/flat_netlist.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace sta::test
{
    using sta::netlist::FlatNetlist;

    const std::filesystem::path data_dir = STA_TEST_DATA_DIR;
    // Layout Engine's synthetic libraries and cells.v.
    const std::filesystem::path liberty_data_dir = LIBERTY_TEST_DATA_DIR;

    // The synthetic NLDM library again as library `name`, its cells called
    // `<name>_<size>` for `<name>_X1` (`<name>_<size>B` for `_X2`): the same but for its tables' values and its
    // capacitances, `scale` times and 1 / `scale` times as large, and its slew thresholds.
    inline std::string sized_library(const std::string &name, const std::string &size, double scale, int lower = 20)
    {
        std::ifstream in(liberty_data_dir / "sta_tt_0p9v_nldm.lib");
        std::string out, line;
        const auto scaled = [](const std::string &text, double by)
        {
            std::string result;
            for (std::size_t i = 0; i < text.size();)
                if (std::isdigit(static_cast<unsigned char>(text[i])))
                {
                    std::size_t used = 0;
                    result += std::format("{}", std::stod(text.substr(i), &used) * by);
                    i += used;
                }
                else
                    result += text[i++];
            return result;
        };
        bool values = false;
        while (std::getline(in, line))
        {
            const std::size_t colon = line.find(" : ");
            values = values || line.contains("values (");
            if (line.starts_with("library ("))
                line = "library (" + name + ") {";
            else if (const std::size_t cell = line.find("cell ("); cell != std::string::npos && line.contains("_X"))
                line = line.substr(0, line.find("_X")) + "_" + size + (line.contains("_X1") ? "" : "B") + ") {";
            else if (values)
                line = scaled(line, scale);
            else if (line.contains(" capacitance : "))
                line = line.substr(0, colon) + scaled(line.substr(colon), 1 / scale);
            else if (line.contains("slew_lower_threshold"))
                line = std::format("{} : {};", line.substr(0, colon), lower);
            else if (line.contains("slew_upper_threshold"))
                line = std::format("{} : {};", line.substr(0, colon), 100 - lower);
            values = values && !line.contains(");");
            out += line + "\n";
        }
        return out;
    }

    // A session with the synthetic NLDM library and one design read from
    // `verilog` (a fixture name or Verilog text) with cells.v, linked. A text with
    // that library's name takes its place.
    struct DesignFixture
    {
        le::Session session;
        le::DesignId top;
        le::SchematicId schematic;
        std::shared_ptr<const le::liberty::CompiledLibraries> libraries;
        sta::util::MessageLog messages;

        explicit DesignFixture(const std::string &design, const std::string &text = {}, const std::vector<std::string> &liberty_texts = {})
        {
            le::ext::register_all();
            std::vector<std::string> libs;
            if (std::ranges::none_of(liberty_texts, [](const std::string &t) { return t.contains("\nlibrary (sta_tt_0p9v) {"); }))
                libs.push_back((liberty_data_dir / "sta_tt_0p9v_nldm.lib").string());
            std::string verilog = (data_dir / "verilog" / (design + ".v")).string();
            if (!text.empty())
            {
                verilog = (std::filesystem::temp_directory_path() / std::format("sta_netlist_{}_{}.v", getpid(), design)).string();
                std::ofstream(verilog) << text;
            }
            {
                le::ext::WriteView view = session.write("setup");
                auto builds = le::liberty::build_files(libs);
                std::vector<std::string> paths = libs;
                for (std::size_t i = 0; i < liberty_texts.size(); ++i)
                {
                    paths.push_back(std::format("extra{}.lib", i));
                    builds.push_back(le::liberty::build_text(liberty_texts[i], paths.back()));
                }
                auto loaded = le::liberty::load_libraries(view, std::move(builds), paths);
                EXPECT_TRUE(loaded) << (loaded ? "" : loaded.error().front().text);
                const std::vector<std::string> files{(liberty_data_dir / "cells.v").string(), verilog};
                auto read = view.read_verilog(files, true, "d_" + design);
                EXPECT_TRUE(read) << read.error();
                (void)view.link_unresolved_instances();
                const le::Root &root = view.root();
                top = root.get_design_by_name(root.get_library_by_name("d_" + design), design);
                schematic = root.get_design_schematic(top);
                EXPECT_TRUE(view.set_current_schematic(schematic));
                libraries = le::liberty::CompiledLibraries::compile(root, nullptr, true);
            }
            if (!text.empty())
                std::filesystem::remove(verilog);
        }

        sta::Result<std::shared_ptr<const FlatNetlist>> link(bool allow_black_boxes = false, le::LayoutId layout = {})
        {
            le::ext::ReadView view = session.read();
            return FlatNetlist::link(view, libraries, {.top = top, .allow_black_boxes = allow_black_boxes, .layout = layout}, &messages);
        }

        // Gives an instance of the top design (or of `in`) another library cell, as a
        // resize does; `cell` needs no Verilog module.
        void swap(const std::string &instance, const std::string &cell, le::SchematicId in = {})
        {
            le::ext::WriteView view = session.write("swap");
            swap(view, instance, cell, in);
        }
        void swap(le::ext::WriteView &view, const std::string &instance, const std::string &cell, le::SchematicId in = {})
        {
            const le::Root &root = view.root();
            const le::LibraryId library = root.get_design(top)->library;
            le::DesignId design = root.get_design_by_name(library, cell);
            if (!design.valid())
                design = view.create_design({.library = library, .name = cell}).value();
            const auto id = root.get_instance_by_name(in.valid() ? in : schematic, instance);
            const auto done = view.update_instance(id, {.reference_design = design});
            EXPECT_TRUE(done) << instance << " " << cell;
        }

        // Connects a pin of an instance of the top design (or of `in`) to a net,
        // or to none, making the Pin when there is none.
        void connect(le::ext::WriteView &view, const std::string &instance, const std::string &pin, const std::string &net, le::SchematicId in = {})
        {
            const le::Root &root = view.root();
            const le::SchematicId schematic = in.valid() ? in : this->schematic;
            const auto id = root.get_instance_by_name(schematic, instance);
            const auto to = net.empty() ? le::NetId{} : root.get_net_by_name(schematic, net);
            EXPECT_TRUE(id.valid() && (net.empty() || to.valid())) << instance << " " << net;
            if (const auto p = root.get_pin_by_name(id, pin); p.valid())
                EXPECT_TRUE(view.update_pin(p, {.net = to})) << instance << "/" << pin;
            else
                EXPECT_TRUE(view.create_pin({.instance = id, .name = pin, .net = to})) << instance << "/" << pin;
        }
        // Adds an instance to the top design: its pins' names and nets.
        void add(le::ext::WriteView &view, const std::string &name, const std::string &cell, const std::vector<std::pair<std::string, std::string>> &pins)
        {
            const le::Root &root = view.root();
            const le::LibraryId library = root.get_design(top)->library;
            const auto made = view.create_instance({.schematic = schematic, .name = name, .reference_design = root.get_design_by_name(library, cell)});
            ASSERT_TRUE(made) << name;
            for (const auto &[pin, net] : pins)
                connect(view, name, pin, net);
        }
        // Puts a buffer in front of the `loads` (instance, pin) of a net.
        void buffer(le::ext::WriteView &view, const std::string &name, const std::string &net, const std::vector<std::pair<std::string, std::string>> &loads,
                    const std::string &cell = "BUF_X1")
        {
            ASSERT_TRUE(view.create_net({.schematic = schematic, .name = name + "_z"}));
            add(view, name, cell, {{"A", net}, {"Z", name + "_z"}});
            for (const auto &[instance, pin] : loads)
                connect(view, instance, pin, name + "_z");
        }

        std::uint64_t count(std::string_view id) const
        {
            for (const auto &entry : messages.counts())
                if (entry.id == id)
                    return entry.count;
            return 0;
        }
    };

}
