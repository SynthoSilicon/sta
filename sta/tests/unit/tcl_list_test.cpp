// The Tcl-list codec against canonical forms captured from real Tcl
// (tests/data/util/tcl_lists.txt, written by gen_tcl_lists.tcl; the Tcl test
// util_test.tcl checks the file still matches the running Tcl).

#include "util/tcl_list.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

namespace
{
    std::string unescape(const std::string &text)
    {
        std::string out;
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == '\\' && i + 1 < text.size())
            {
                const char c = text[++i];
                out += c == 'n' ? '\n' : c == 't' ? '\t' : c;
            }
            else
                out += text[i];
        }
        return out;
    }

    struct Case
    {
        std::string input, canonical;
        std::size_t count;
    };

    std::vector<Case> cases()
    {
        std::ifstream file(STA_TEST_DATA_DIR "/util/tcl_lists.txt");
        std::vector<Case> result;
        std::string line;
        while (std::getline(file, line))
        {
            const std::size_t a = line.find('\t'), b = line.find('\t', a + 1);
            result.push_back({unescape(line.substr(0, a)), unescape(line.substr(a + 1, b - a - 1)), std::stoul(line.substr(b + 1))});
        }
        return result;
    }
}

TEST(TclList, MatchesRealTcl)
{
    const std::vector<Case> all = cases();
    ASSERT_GE(all.size(), 60u);
    for (const Case &c : all)
    {
        const auto elements = sta::util::split_tcl_list(c.input);
        ASSERT_TRUE(elements.has_value()) << "input: " << c.input << ": " << elements.error().text;
        EXPECT_EQ(elements->size(), c.count) << "input: " << c.input;
        EXPECT_EQ(sta::util::join_tcl_list(*elements), c.canonical) << "input: " << c.input;
        // The canonical form splits back to the same elements.
        const auto again = sta::util::split_tcl_list(c.canonical);
        ASSERT_TRUE(again.has_value()) << c.canonical;
        EXPECT_EQ(*again, *elements) << "canonical: " << c.canonical;
    }
}

TEST(TclList, VerilogEscapedNamesRoundTrip)
{
    const std::vector<std::string> names = {"\\u_core/r[0] ", "\\bus[3] ", "u1/u2/A", "a{b", "x}", "#hash"};
    const auto back = sta::util::split_tcl_list(sta::util::join_tcl_list(names));
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(*back, names);
}

TEST(TclList, ReportsMalformedLists)
{
    EXPECT_FALSE(sta::util::split_tcl_list("{a b").has_value());
    EXPECT_FALSE(sta::util::split_tcl_list("\"a b").has_value());
    EXPECT_FALSE(sta::util::split_tcl_list("{a}b").has_value());
    EXPECT_FALSE(sta::util::split_tcl_list("\"a\"b").has_value());
    EXPECT_EQ(sta::util::split_tcl_list("{a b").error().id, "STA-API-003");
}

TEST(TclList, QuotesHashOnlyFirst)
{
    EXPECT_EQ(sta::util::quote_tcl_element("#x", true), "{#x}");
    EXPECT_EQ(sta::util::quote_tcl_element("#x", false), "#x");
    EXPECT_EQ(sta::util::quote_tcl_element("#x}", true), "\\#x\\}");
}
