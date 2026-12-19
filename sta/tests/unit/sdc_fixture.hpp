#pragma once
// A session with the hier design linked and mode `default`, running SDC
// commands through the command table; nested [get_*]/[all_*] are
// substituted first, as Tcl would.

#include "design_fixture.hpp"
#include "model/mode.hpp"
#include "sdc/command_table.hpp"
#include "sdc/objects.hpp"

#include <gtest/gtest.h>

namespace sta::test
{
    struct SdcFixture : DesignFixture
    {
        std::shared_ptr<const netlist::FlatNetlist> netlist;
        le::StaModeId mode;
        util::MessageLog log;

        explicit SdcFixture(const std::string &design = "hier", const std::string &text = {}, const std::vector<std::string> &liberty_texts = {})
            : DesignFixture(design, text, liberty_texts)
        {
            netlist = *link();
            le::ext::WriteView view = session.write("mode");
            mode = *model::ensure_mode(view, "default");
        }

        Result<std::string> run(std::string_view text, std::string_view version = {})
        {
            std::string cmdline(text);
            for (std::size_t open = cmdline.find('['); open != std::string::npos; open = cmdline.find('[', open + 1))
            {
                const std::string_view rest = std::string_view(cmdline).substr(open + 1);
                if (!rest.starts_with("get_") && !rest.starts_with("all_") && !rest.starts_with("current_design"))
                    continue;
                const std::size_t close = cmdline.find(']', open);
                auto inner = run(cmdline.substr(open + 1, close - open - 1));
                if (!inner)
                    return inner;
                cmdline.replace(open, close - open + 1, "{" + *inner + "}");
            }
            // [concat a b] of substituted lists: one list.
            for (std::size_t open = cmdline.find("[concat "); open != std::string::npos; open = cmdline.find("[concat ", open))
            {
                int depth = 0;
                std::size_t close = open + 8;
                for (; close < cmdline.size(); ++close)
                    if (cmdline[close] == '{')
                        ++depth;
                    else if (cmdline[close] == '}')
                        --depth;
                    else if (cmdline[close] == ']' && depth == 0)
                        break;
                cmdline.replace(close, 1, "}");
                cmdline.replace(open, 8, "{");
            }
            le::ext::WriteView view = session.write(cmdline);
            sdc::SdcContext context(view, mode, netlist, &log, "t.sdc:1");
            context.set_libraries(libraries);
            if (!version.empty())
                context.set_sdc_version(std::string(version));
            auto result = sdc::exec(sdc::sdc_commands(), context, std::string_view(cmdline));
            if (!result)
                view.fail();
            return result;
        }

        std::string error(std::string_view cmdline)
        {
            auto result = run(cmdline);
            return result ? "" : result.error().id;
        }

        std::uint64_t logged(std::string_view id) const
        {
            for (const auto &entry : log.counts())
                if (entry.id == id)
                    return entry.count;
            return 0;
        }

        // The mode's objects of a class, in order (see STA_ALL).
        template <typename ListFn, typename GetFn>
        auto all_of(ListFn list, GetFn get)
        {
            le::ext::ReadView view = session.read();
            using Data = std::remove_cvref_t<decltype(get(view.root(), list(view.root(), mode).front()))>;
            std::vector<Data> out;
            for (auto id : list(view.root(), mode))
                out.push_back(get(view.root(), id));
            return out;
        }
    };
}

// The data of every object of a constraint class in the fixture's mode:
// STA_ALL(f, io_delay, io_delays).
#define STA_ALL(f, snake, list)                                                                                                  \
    (f).all_of([](const le::Root &r, le::StaModeId m) -> const auto & { return r.get_sta_mode_##list(m); },                      \
               [](const le::Root &r, auto id) { return *r.get_sta_##snake(id); })
