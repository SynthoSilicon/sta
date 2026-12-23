#pragma once
// A session with the hier design linked and mode `default`, running SDC
// commands through the command table; nested [get_*]/[all_*] are
// substituted first, as Tcl would.

#include "design_fixture.hpp"
#include "model/mode.hpp"
#include "sdc/command_table.hpp"
#include "sdc/objects.hpp"
#include "util/tcl_list.hpp"

#include <gtest/gtest.h>

namespace sta::test
{
    /// @brief The full names of the objects in a command's result, a list of tokens.
    inline std::vector<std::string> object_names(const sdc::SdcContext &context, std::string_view tokens)
    {
        std::vector<std::string> out;
        const auto words = util::split_tcl_list(tokens);
        EXPECT_TRUE(words) << tokens;
        for (const std::string &word : words.value_or(std::vector<std::string>{}))
        {
            const auto ref = sdc::resolve(context, word);
            EXPECT_TRUE(ref) << word;
            if (ref)
                out.push_back(sdc::full_name(context, *ref));
        }
        return out;
    }

    /// @brief For STA_DELETE: every object of the class.
    inline constexpr auto all_objects = [](const auto &) { return true; };
    /// @brief For STA_DELETE: the constraints on just this object.
    inline auto on(std::string name)
    {
        return [name = std::move(name)](const auto &d) { return d.objects == std::vector<std::string>{name}; };
    }
    /// @brief For STA_DELETE: the clock of this name.
    inline auto named(std::string name)
    {
        return [name = std::move(name)](const auto &d) { return d.name == name; };
    }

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

        // The names of the objects a query returns, in its order.
        std::vector<std::string> names(std::string_view query)
        {
            const auto result = run(query);
            EXPECT_TRUE(result) << query << ": " << (result ? "" : result.error().text);
            le::ext::WriteView view = session.write("names");
            sdc::SdcContext context(view, mode, netlist);
            context.set_libraries(libraries);
            return object_names(context, result.value_or(""));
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

        // Deletes the mode's objects of a class that `which` picks, as one edit
        // (see STA_DELETE).
        template <typename ListFn, typename GetFn, typename DeleteFn, typename Which>
        void delete_where(ListFn list, GetFn get, DeleteFn erase, Which which)
        {
            le::ext::WriteView view = session.write("delete");
            const auto &listed = list(view.root(), mode);
            const std::vector ids(listed.begin(), listed.end());
            std::size_t deleted = 0;
            for (const auto id : ids)
                if (which(get(view.root(), id)))
                {
                    EXPECT_TRUE(erase(view, id));
                    ++deleted;
                }
            EXPECT_GT(deleted, 0u);
        }
    };
}

// The data of every object of a constraint class in the fixture's mode:
// STA_ALL(f, io_delay, io_delays).
#define STA_ALL(f, snake, list)                                                                                                  \
    (f).all_of([](const le::Root &r, le::StaModeId m) -> const auto & { return r.get_sta_mode_##list(m); },                      \
               [](const le::Root &r, auto id) { return *r.get_sta_##snake(id); })

// Deletes the objects of a constraint class in the fixture's mode that
// `which` picks, as delete_sta_* does: STA_DELETE(f, io_delay, io_delays, on("d")).
#define STA_DELETE(f, snake, list, which)                                                                                        \
    (f).delete_where([](const le::Root &r, le::StaModeId m) -> const auto & { return r.get_sta_mode_##list(m); },                \
                     [](const le::Root &r, auto id) -> const auto & { return *r.get_sta_##snake(id); },                          \
                     [](le::ext::WriteView &v, auto id) { return v.delete_sta_##snake(id).has_value(); }, which)
