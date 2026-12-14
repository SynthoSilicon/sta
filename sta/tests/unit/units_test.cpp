#include "util/units.hpp"

#include <gtest/gtest.h>

using sta::util::format_unit;
using sta::util::parse_unit;
using sta::util::Quantity;

TEST(Units, ParsesLibertyAndSdcForms)
{
    EXPECT_DOUBLE_EQ(parse_unit("1ns", Quantity::time).value(), 1e-9);
    EXPECT_DOUBLE_EQ(parse_unit("10ps", Quantity::time).value(), 10e-12);
    EXPECT_DOUBLE_EQ(parse_unit("ns", Quantity::time).value(), 1e-9);
    EXPECT_DOUBLE_EQ(parse_unit("1pf", Quantity::capacitance).value(), 1e-12);
    EXPECT_DOUBLE_EQ(parse_unit("1fF", Quantity::capacitance).value(), 1e-15);
    EXPECT_DOUBLE_EQ(parse_unit("1kohm", Quantity::resistance).value(), 1e3);
    EXPECT_DOUBLE_EQ(parse_unit("1ohm", Quantity::resistance).value(), 1.0);
    EXPECT_DOUBLE_EQ(parse_unit("1mV", Quantity::voltage).value(), 1e-3);
    EXPECT_DOUBLE_EQ(parse_unit("1V", Quantity::voltage).value(), 1.0);
    EXPECT_DOUBLE_EQ(parse_unit("1uA", Quantity::current).value(), 1e-6);
    EXPECT_DOUBLE_EQ(parse_unit("1nW", Quantity::power).value(), 1e-9);
    EXPECT_DOUBLE_EQ(parse_unit("1MW", Quantity::power).value(), 1e6);
    EXPECT_DOUBLE_EQ(parse_unit(" 1 ns ", Quantity::time).value(), 1e-9);
}

TEST(Units, RejectsWrongOrMalformedUnits)
{
    EXPECT_FALSE(parse_unit("1pf", Quantity::time).has_value());
    EXPECT_FALSE(parse_unit("1xs", Quantity::time).has_value());
    EXPECT_FALSE(parse_unit("-1ns", Quantity::time).has_value());
    EXPECT_FALSE(parse_unit("", Quantity::time).has_value());
    EXPECT_EQ(parse_unit("1q", Quantity::time).error().id, "STA-API-001");
}

TEST(Units, FormatsNames)
{
    EXPECT_EQ(format_unit(1e-9, Quantity::time), "ns");
    EXPECT_EQ(format_unit(10e-12, Quantity::time), "10ps");
    EXPECT_EQ(format_unit(1e-12, Quantity::capacitance), "pF");
    EXPECT_EQ(format_unit(1e3, Quantity::resistance), "kohm");
    EXPECT_EQ(format_unit(1.0, Quantity::voltage), "V");
    EXPECT_EQ(format_unit(1e-3, Quantity::current), "mA");
}

TEST(Units, UserUnitsDefaultAndConvert)
{
    sta::util::UserUnits units;
    EXPECT_EQ(units.name(Quantity::time), "ns");
    EXPECT_EQ(units.name(Quantity::capacitance), "pF");
    EXPECT_EQ(units.name(Quantity::resistance), "kohm");
    EXPECT_EQ(units.name(Quantity::voltage), "V");
    EXPECT_EQ(units.name(Quantity::current), "mA");
    EXPECT_EQ(units.name(Quantity::power), "mW");
    EXPECT_DOUBLE_EQ(units.to_si(Quantity::time, 1.5), 1.5e-9);
    EXPECT_DOUBLE_EQ(units.to_user(Quantity::capacitance, 2e-15), 2e-3);
    units.set_scale(Quantity::time, 1e-12);
    EXPECT_EQ(units.name(Quantity::time), "ps");
    EXPECT_DOUBLE_EQ(units.to_user(Quantity::time, 1e-9), 1000.0);
}
