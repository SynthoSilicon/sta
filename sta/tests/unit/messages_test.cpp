#include "util/messages.hpp"

#include <gtest/gtest.h>

#include <thread>
#include <vector>

using sta::util::MessageLog;
using sta::util::Severity;

TEST(Messages, ValidIds)
{
    EXPECT_TRUE(MessageLog::valid_id("STA-SDC-012"));
    EXPECT_TRUE(MessageLog::valid_id("STA-SI-001"));
    EXPECT_FALSE(MessageLog::valid_id("STA-XYZ-001"));
    EXPECT_FALSE(MessageLog::valid_id("STA-SDC-12"));
    EXPECT_FALSE(MessageLog::valid_id("STA-SDC-0123"));
    EXPECT_FALSE(MessageLog::valid_id("SDC-012"));
}

TEST(Messages, FormatsWithAndWithoutSource)
{
    MessageLog log;
    EXPECT_TRUE(log.report("STA-SDC-012", Severity::warning, "no such clock", "top.sdc:7"));
    EXPECT_TRUE(log.report("STA-LNK-001", Severity::error, "bad table"));
    const auto lines = log.take_output();
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0], "top.sdc:7: [STA-SDC-012] Warning: no such clock");
    EXPECT_EQ(lines[1], "[STA-LNK-001] Error: bad table");
    EXPECT_TRUE(log.take_output().empty());
}

TEST(Messages, LimitThenCount)
{
    MessageLog log;
    log.set_limit("STA-SDC-001", 2);
    for (int i = 0; i < 5; ++i)
        log.report("STA-SDC-001", Severity::warning, "w");
    const auto lines = log.take_output();
    ASSERT_EQ(lines.size(), 3u);  // two messages and the limit notice
    EXPECT_NE(lines[2].find("limit of 2 reached"), std::string::npos);
    const auto count = log.count("STA-SDC-001").value();
    EXPECT_EQ(count.count, 5u);
    EXPECT_EQ(count.printed, 2u);
    EXPECT_EQ(log.limit("STA-SDC-001"), 2u);
    EXPECT_EQ(log.limit("STA-SDC-002"), MessageLog::default_limit);
}

TEST(Messages, DefaultLimitAppliesToEveryId)
{
    MessageLog log;
    log.set_limit(0);
    EXPECT_FALSE(log.report("STA-PAR-001", Severity::info, "x"));
    EXPECT_EQ(log.count("STA-PAR-001")->count, 1u);
}

TEST(Messages, SuppressStillCounts)
{
    MessageLog log;
    log.suppress("STA-LNK-003");
    EXPECT_FALSE(log.report("STA-LNK-003", Severity::warning, "unconnected"));
    EXPECT_TRUE(log.suppressed("STA-LNK-003"));
    EXPECT_EQ(log.count("STA-LNK-003")->count, 1u);
    EXPECT_NE(log.report_text().find("(suppressed)"), std::string::npos);
    log.unsuppress("STA-LNK-003");
    EXPECT_TRUE(log.report("STA-LNK-003", Severity::warning, "unconnected"));
    EXPECT_EQ(log.total(Severity::warning), 2u);
}

TEST(Messages, SinkReceivesLines)
{
    MessageLog log;
    std::vector<std::string> seen;
    log.set_sink([&](const std::string &line) { seen.push_back(line); });
    log.report("STA-RPT-001", Severity::info, "hello");
    EXPECT_EQ(seen.size(), 1u);
    EXPECT_TRUE(log.take_output().empty());
}

TEST(Messages, ReportTextListsIdsInOrder)
{
    MessageLog log;
    EXPECT_EQ(log.report_text(), "No messages.\n");
    log.report("STA-SDC-002", Severity::warning, "b", "f.sdc:2");
    log.report("STA-LNK-001", Severity::error, "a");
    const std::string text = log.report_text();
    EXPECT_LT(text.find("STA-LNK-001"), text.find("STA-SDC-002"));
    EXPECT_NE(text.find("f.sdc:2: b"), std::string::npos);
}

TEST(Messages, ConcurrentReportsAreAllCounted)
{
    MessageLog log;
    log.set_limit(0);
    std::vector<std::jthread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&] { for (int i = 0; i < 1000; ++i) log.report("STA-DLY-001", Severity::warning, "x"); });
    threads.clear();
    EXPECT_EQ(log.count("STA-DLY-001")->count, 4000u);
}
