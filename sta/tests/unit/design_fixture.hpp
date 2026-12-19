#pragma once
// A session with the synthetic NLDM library (and any extra Liberty texts) and
// one design read from a fixture or from Verilog text with cells.v, for the
// netlist and graph tests.

#include "liberty/store.hpp"
#include "netlist/flat_netlist.hpp"

#include <gtest/gtest.h>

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

    // A session with the synthetic NLDM library and one design read from
    // `verilog` (a fixture name or Verilog text) with cells.v, linked.
    struct DesignFixture
    {
        le::Session session;
        le::DesignId top;
        le::SchematicId schematic;
        std::shared_ptr<const sta::liberty::CompiledLibraries> libraries;
        sta::util::MessageLog messages;

        explicit DesignFixture(const std::string &design, const std::string &text = {}, const std::vector<std::string> &liberty_texts = {})
        {
            le::ext::register_all();
            sta::util::Executor executor(1);
            const std::vector<std::string> libs{(data_dir / "liberty" / "sta_tt_0p9v_nldm.lib").string()};
            std::string verilog = (data_dir / "verilog" / (design + ".v")).string();
            if (!text.empty())
            {
                verilog = (std::filesystem::temp_directory_path() / std::format("sta_netlist_{}_{}.v", getpid(), design)).string();
                std::ofstream(verilog) << text;
            }
            {
                le::ext::WriteView view = session.write("setup");
                auto builds = sta::liberty::build_files(executor, libs);
                std::vector<std::string> paths = libs;
                for (std::size_t i = 0; i < liberty_texts.size(); ++i)
                {
                    paths.push_back(std::format("extra{}.lib", i));
                    builds.push_back(sta::liberty::build_text(liberty_texts[i], paths.back()));
                }
                auto loaded = sta::liberty::load_libraries(view, std::move(builds), paths);
                EXPECT_TRUE(loaded);
                const std::vector<std::string> files{(data_dir / "liberty" / "cells.v").string(), verilog};
                auto read = view.read_verilog(files, true, "d_" + design);
                EXPECT_TRUE(read) << read.error();
                (void)view.link_unresolved_instances();
                const le::Root &root = view.root();
                top = root.get_design_by_name(root.get_library_by_name("d_" + design), design);
                schematic = root.get_design_schematic(top);
                EXPECT_TRUE(view.set_current_schematic(schematic));
                libraries = sta::liberty::CompiledLibraries::compile(root, nullptr, true);
            }
            if (!text.empty())
                std::filesystem::remove(verilog);
        }

        sta::Result<std::shared_ptr<const FlatNetlist>> link(bool allow_black_boxes = false, le::LayoutId layout = {})
        {
            le::ext::ReadView view = session.read();
            return FlatNetlist::link(view.root(), libraries, {.top = top, .allow_black_boxes = allow_black_boxes, .layout = layout}, &messages);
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
