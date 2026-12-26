#pragma once
// A timed design whose reports are read as text.

#include "path_listing.hpp"

#include "model/mode.hpp"

#include <string>
#include <vector>

namespace sta::test
{
    struct TextReports : Paths
    {
        using Paths::Paths;

        static constexpr const char *date = "2026-01-02 03:04:05";

        template <typename Fn>
        std::string text(Fn fn, const std::vector<std::string> &args = {})
        {
            const le::ext::ReadView view = session.read();
            const auto made = fn(*engine, view, args, date);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            return made.value_or("");
        }
        // The report without its first lines.
        template <typename Fn>
        std::string body(Fn fn, const std::vector<std::string> &args = {})
        {
            const std::string all = text(fn, args);
            const std::size_t end = all.find("\n\n");
            return end == std::string::npos ? all : all.substr(end + 2);
        }
        // The id of the error, empty for none.
        template <typename Fn>
        std::string refused(Fn fn, const std::vector<std::string> &args)
        {
            const le::ext::ReadView view = session.read();
            const auto made = fn(*engine, view, args, date);
            return made ? "" : made.error().id;
        }
        // The first row of a report that ends in `last`, as words.
        static std::vector<std::string> row(const std::string &report, const std::string &last)
        {
            std::size_t at = 0;
            while (at < report.size())
            {
                const std::size_t end = std::min(report.find('\n', at), report.size());
                const std::string line = report.substr(at, end - at);
                at = end + 1;
                if (!line.ends_with(" " + last) && line != last)
                    continue;
                std::vector<std::string> words;
                for (std::size_t i = 0; i < line.size();)
                {
                    const std::size_t from = line.find_first_not_of(' ', i);
                    if (from == std::string::npos)
                        break;
                    i = std::min(line.find(' ', from), line.size());
                    words.push_back(line.substr(from, i - from));
                }
                return words;
            }
            return {};
        }

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            const auto set = sta::model::set_option(view, name, value);
            EXPECT_TRUE(set) << name;
        }
        void undo(int times = 1)
        {
            for (int i = 0; i < times; ++i)
                ASSERT_TRUE(session.write().undo());
        }

        // A scenario with a mode of its own, which sdc() then goes to.
        le::StaScenarioId second(const std::string &name)
        {
            le::ext::WriteView view = session.write("second");
            mode = *sta::model::ensure_mode(view, name);
            const auto made = view.create_sta_scenario(sta::model::default_scenario(name, mode, view.root().get_sta_scenario(scenario)->corner));
            EXPECT_TRUE(made);
            return made.value_or(le::StaScenarioId{});
        }
    };
}
