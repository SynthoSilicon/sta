#include "util/interpolate.hpp"

#include <gtest/gtest.h>

#include <vector>

using sta::util::bracket;
using sta::util::interpolate;

namespace
{
    template <class T>
    std::span<const T> s(const std::vector<T> &v) { return std::span<const T>(v); }
}

TEST(Interpolate, Bracket)
{
    const std::vector<double> index = {1, 2, 4};
    EXPECT_EQ(bracket(s(index), 3.0).lo, 1u);
    EXPECT_DOUBLE_EQ(bracket(s(index), 3.0).t, 0.5);
    EXPECT_EQ(bracket(s(index), 0.0).lo, 0u);
    EXPECT_DOUBLE_EQ(bracket(s(index), 0.0).t, -1.0);
    EXPECT_EQ(bracket(s(index), 6.0).lo, 1u);
    EXPECT_DOUBLE_EQ(bracket(s(index), 6.0).t, 2.0);
    EXPECT_DOUBLE_EQ(bracket(s(index), 4.0).t, 1.0);
}

TEST(Interpolate, OneDimensionAndExtrapolation)
{
    const std::vector<float> index = {0.0f, 1.0f, 3.0f};
    const std::vector<float> values = {10.0f, 20.0f, 40.0f};
    EXPECT_DOUBLE_EQ(interpolate(s(index), s(values), 0.5), 15.0);
    EXPECT_DOUBLE_EQ(interpolate(s(index), s(values), 2.0), 30.0);
    EXPECT_DOUBLE_EQ(interpolate(s(index), s(values), 4.0), 50.0);  // past the end
    EXPECT_DOUBLE_EQ(interpolate(s(index), s(values), -1.0), 0.0);  // before the start
}

TEST(Interpolate, SinglePointIndexIsConstant)
{
    const std::vector<double> one = {5.0};
    const std::vector<double> value = {7.0};
    EXPECT_DOUBLE_EQ(interpolate(s(one), s(value), -100.0), 7.0);
}

TEST(Interpolate, TwoDimensionsIsBilinear)
{
    // v = 1 + 2x + 3y + xy, exact under bilinear interpolation.
    const std::vector<double> x = {0, 1, 3}, y = {0, 2};
    std::vector<double> v;
    for (double xi : x)
        for (double yj : y)
            v.push_back(1 + 2 * xi + 3 * yj + xi * yj);
    for (double xq : {0.5, 2.0, 4.0})
        for (double yq : {0.5, 1.0, -1.0, 3.0})
            EXPECT_NEAR(interpolate(s(x), s(y), s(v), xq, yq), 1 + 2 * xq + 3 * yq + xq * yq, 1e-12) << xq << "," << yq;
}

TEST(Interpolate, TwoDimensionsWithOnePointAxis)
{
    const std::vector<double> x = {0, 1}, y = {5};
    const std::vector<double> v = {10, 20};
    EXPECT_DOUBLE_EQ(interpolate(s(x), s(y), s(v), 0.25, 99.0), 12.5);
}

TEST(Interpolate, ThreeDimensionsIsTrilinear)
{
    const std::vector<double> a = {0, 1}, b = {0, 2, 4}, c = {1, 3};
    std::vector<double> v;
    const auto f = [](double x, double y, double z) { return 1 + x + 2 * y + 3 * z + x * y * z; };
    for (double ai : a)
        for (double bj : b)
            for (double ck : c)
                v.push_back(f(ai, bj, ck));
    EXPECT_NEAR(interpolate(s(a), s(b), s(c), s(v), 0.5, 1.0, 2.0), f(0.5, 1.0, 2.0), 1e-12);
    EXPECT_NEAR(interpolate(s(a), s(b), s(c), s(v), 0.25, 3.0, 1.5), f(0.25, 3.0, 1.5), 1e-12);
}
