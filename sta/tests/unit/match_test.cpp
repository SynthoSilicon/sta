#include "util/match.hpp"

#include <gtest/gtest.h>

using sta::util::glob_match;
using sta::util::Pattern;

TEST(Glob, StarAndQuestion)
{
    EXPECT_TRUE(glob_match("*", ""));
    EXPECT_TRUE(glob_match("u*", "u1/u2"));
    EXPECT_TRUE(glob_match("*/A", "u1/u2/A"));
    EXPECT_TRUE(glob_match("u?/u2", "u1/u2"));
    EXPECT_FALSE(glob_match("u?", "u12"));
    EXPECT_TRUE(glob_match("a*b*c", "aXXbYYc"));
    EXPECT_FALSE(glob_match("a*b*c", "aXXbYY"));
    EXPECT_TRUE(glob_match("**x", "abx"));
}

TEST(Glob, SetsAndEscapes)
{
    EXPECT_TRUE(glob_match("r[0-3]", "r2"));
    EXPECT_FALSE(glob_match("r[0-3]", "r5"));
    EXPECT_TRUE(glob_match("r[abc]", "rb"));
    EXPECT_TRUE(glob_match("bus\\[3\\]", "bus[3]"));
    EXPECT_FALSE(glob_match("bus[3]", "bus[3]"));  // [3] is a set, as in Tcl
    EXPECT_TRUE(glob_match("bus[3]", "bus3"));
    EXPECT_TRUE(glob_match("a\\*", "a*"));
    EXPECT_FALSE(glob_match("a\\*", "ab"));
}

TEST(Glob, Nocase)
{
    EXPECT_FALSE(glob_match("CLK*", "clk_a"));
    EXPECT_TRUE(glob_match("CLK*", "clk_a", true));
    EXPECT_TRUE(glob_match("[A-C]x", "bX", true));
}

TEST(Pattern, Kinds)
{
    const Pattern exact = Pattern::make("u1/A").value();
    EXPECT_EQ(exact.kind(), Pattern::Kind::exact);
    EXPECT_TRUE(exact.matches("u1/A"));
    EXPECT_FALSE(exact.matches("u1/a"));
    EXPECT_TRUE(Pattern::make("u1/A", false, true).value().matches("U1/a"));

    const Pattern glob = Pattern::make("u*/A").value();
    EXPECT_EQ(glob.kind(), Pattern::Kind::glob);
    EXPECT_TRUE(glob.matches("u7/A"));
}

TEST(Pattern, RegexpIsAnchored)
{
    const Pattern re = Pattern::make("u[0-9]+/A", true).value();
    EXPECT_TRUE(re.matches("u12/A"));
    EXPECT_FALSE(re.matches("xu12/A"));
    EXPECT_FALSE(re.matches("u12/AB"));
    EXPECT_TRUE(Pattern::make("CLK.*", true, true).value().matches("clk_a"));
    const auto bad = Pattern::make("(", true);
    ASSERT_FALSE(bad.has_value());
    EXPECT_EQ(bad.error().id, "STA-API-002");
}
