// The command-name rule of plan §4.9, tested on the checker itself. The Tcl
// test tests/tcl/model_test.tcl runs it over every registered command.

#include "model/command_names.hpp"

#include <gtest/gtest.h>

namespace
{
    using sta::model::check_command_name;
    using sta::model::check_command_names;
    using sta::model::same_word;

    const std::vector<std::string> generated{
        "get_sta_analyses", "update_sta_analysis", "delete_sta_analysis",
        "get_sta_summaries", "create_sta_corner",  "update_sta_snapshot",
        "current_sta_scenario",
    };

    TEST(CommandNames, PluralsAreTheSameWord)
    {
        EXPECT_TRUE(same_word("clock", "clocks"));
        EXPECT_TRUE(same_word("summary", "summaries"));
        EXPECT_TRUE(same_word("analysis", "analyses"));
        EXPECT_TRUE(same_word("class", "classes"));
        EXPECT_FALSE(same_word("time", "timing"));
        EXPECT_FALSE(same_word("set", "get"));
        EXPECT_FALSE(same_word("is", "es"));
    }

    TEST(CommandNames, GoodNamesPass)
    {
        for (const char *name : {"sta_update_timing", "sta_set_option", "sta_report_timing", "sta_read_liberty",
                                 "sta_reset", "sta_report_analysis", "sta_set_active_scenarios"})
            EXPECT_EQ(check_command_name(name, generated), std::nullopt) << name;
    }

    TEST(CommandNames, GetAndCreatePrefixesFail)
    {
        EXPECT_NE(check_command_name("sta_get_x", generated), std::nullopt);
        EXPECT_NE(check_command_name("sta_get_timing_paths", generated), std::nullopt);
        EXPECT_NE(check_command_name("sta_create_clock", generated), std::nullopt);
    }

    TEST(CommandNames, ReorderedGeneratedNamesFail)
    {
        const auto problem = check_command_name("sta_update_analysis", generated);
        ASSERT_NE(problem, std::nullopt);
        EXPECT_NE(problem->find("update_sta_analysis"), std::string::npos) << *problem;
        EXPECT_NE(check_command_name("sta_update_snapshot", generated), std::nullopt);
        EXPECT_NE(check_command_name("sta_analysis_delete", generated), std::nullopt);
        EXPECT_NE(check_command_name("sta_scenario_current", generated), std::nullopt);
        // A plural ending doesn't make it different.
        EXPECT_NE(check_command_name("sta_summary_get", generated), std::nullopt);
    }

    TEST(CommandNames, NamesOutsideStaFail)
    {
        EXPECT_NE(check_command_name("report_timing", generated), std::nullopt);
    }

    TEST(CommandNames, EveryProblemIsListed)
    {
        const std::vector<std::string> commands{"sta_update_timing", "sta_get_x", "sta_update_analysis"};
        EXPECT_EQ(check_command_names(commands, generated).size(), 2u);
    }
}
