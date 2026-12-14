#include "util/intern.hpp"

#include <gtest/gtest.h>

#include <string>

TEST(StringPool, EqualStringsShareAnId)
{
    sta::util::StringPool pool;
    const auto a = pool.intern("INV_X1");
    const auto b = pool.intern("NAND2_X1");
    EXPECT_EQ(pool.intern(std::string("INV_") + "X1"), a);
    EXPECT_NE(a, b);
    EXPECT_EQ(a, 0u);
    EXPECT_EQ(b, 1u);
    EXPECT_EQ(pool.str(b), "NAND2_X1");
    EXPECT_EQ(pool.size(), 2u);
    EXPECT_EQ(pool.find("NAND2_X1"), b);
    EXPECT_FALSE(pool.find("NOR2_X1").has_value());
}

TEST(StringPool, ViewsStayValidAsThePoolGrows)
{
    sta::util::StringPool pool;
    const std::string_view first = pool.str(pool.intern("first"));
    for (int i = 0; i < 10000; ++i)
        pool.intern("s" + std::to_string(i));
    EXPECT_EQ(first, "first");
    EXPECT_EQ(pool.find("first"), 0u);
}
