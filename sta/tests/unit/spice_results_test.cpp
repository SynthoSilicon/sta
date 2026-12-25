// The readers of each simulator's measurements (STA-080, plan §5.16.1). The
// ngspice sample is what ngspice 42 printed for a deck of ours; the others are
// written here from the formats as open-source tools read and write them.

#include "spice/results.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <unistd.h>

using le::StaSpiceSimulator;
using sta::spice::Measurement;
using sta::spice::Measurements;
using sta::spice::parse_results;
using sta::spice::read_results;
using sta::spice::results_file;

namespace
{
    std::vector<Measurements> parsed(StaSpiceSimulator simulator, std::string_view text)
    {
        auto out = parse_results(simulator, text);
        EXPECT_TRUE(out) << (out ? "" : out.error().text);
        return out.value_or(std::vector<Measurements>{});
    }
    std::string error(StaSpiceSimulator simulator, std::string_view text)
    {
        const auto out = parse_results(simulator, text);
        return out ? "" : out.error().id + " " + out.error().text;
    }

    const std::string ngspice_log = R"(
Circuit: * meas format

Doing analysis at TEMP = 27.000000 and TNOM = 27.000000

Initial Transient Solution
--------------------------

Node                                   Voltage
----                                   -------
a                                            0
v1#branch                                    0

No. of Data Rows : 3014

  Measurements for Transient Analysis

Error: measure  d_bad  trig(TARG) : out of interval
 .meas tran d_bad trig v(a) val=0.5 rise=1 targ v(b) val=1.5 rise=1 failed!

d_ok                =  7.344776e-11 targ=  1.123448e-09 trig=  1.050000e-09
V_Max               =  1.000000e+00 at=  3.000000e-09
p_calc              =  1.46896e-10
p_bad               =   failed


Total analysis time (seconds) = 0.003

Total elapsed time (seconds) = 0.008 
Stack = 0 bytes.
size = 12
)";
}

TEST(SpiceResults, Ngspice)
{
    EXPECT_EQ(parsed(StaSpiceSimulator::NGSPICE, ngspice_log),
              (std::vector<Measurements>{{{"d_bad", std::nullopt}, {"d_ok", 7.344776e-11}, {"v_max", 1.0}, {"p_calc", 1.46896e-10}, {"p_bad", std::nullopt}}}));
    EXPECT_EQ(error(StaSpiceSimulator::NGSPICE, "Error: unknown subckt: x1 a nosuch\nsize = 3\n"), "STA-SPC-007 there are no measurements")
        << "only what is under the heading is a measurement";
}

TEST(SpiceResults, NgspiceHasAGroupForEachAnalysis)
{
    const auto runs = parsed(StaSpiceSimulator::NGSPICE, ngspice_log + ngspice_log);
    ASSERT_EQ(runs.size(), 2u);
    EXPECT_EQ(runs[0], runs[1]);
}

TEST(SpiceResults, Xyce)
{
    EXPECT_EQ(parsed(StaSpiceSimulator::XYCE, "D_OK = 7.344776e-11\nD_BAD = FAILED\nE = -1.000000e+00 FAILED\n"),
              (std::vector<Measurements>{{{"d_ok", 7.344776e-11}, {"d_bad", std::nullopt}, {"e", std::nullopt}}}));
    EXPECT_EQ(error(StaSpiceSimulator::XYCE, ""), "STA-SPC-007 there are no measurements");
}

TEST(SpiceResults, HspiceWrapsItsColumnsAndHasARowForEachRun)
{
    const std::string text = R"($DATA1 SOURCE='HSPICE' VERSION='X-1' PARAM_COUNT=0
.TITLE '* a deck with words'
 vin              d_ok             d_bad            slew
 temper           alter#
  0.9000           7.345e-11        failed           1.444e-10
  25.0000          1
  1.0000           6.000e-11        5.0e-11          0.
  25.0000          1
)";
    EXPECT_EQ(parsed(StaSpiceSimulator::HSPICE, text),
              (std::vector<Measurements>{{{"vin", 0.9}, {"d_ok", 7.345e-11}, {"d_bad", std::nullopt}, {"slew", 1.444e-10}},
                                         {{"vin", 1.0}, {"d_ok", 6e-11}, {"d_bad", 5e-11}, {"slew", 0.0}}}));
}

TEST(SpiceResults, HspiceFilesThatEndEarlyOrArentResults)
{
    const std::string head = "$DATA1 SOURCE='HSPICE'\n.TITLE 'x'\n a temper alter#\n";
    EXPECT_EQ(error(StaSpiceSimulator::HSPICE, head + " 1.0 25.0\n"), "STA-SPC-007 the file ends after 2 of a run's 3 values");
    EXPECT_EQ(error(StaSpiceSimulator::HSPICE, head + " 1.0 oops 1\n"), "STA-SPC-007 temper has the value oops, which isn't a number");
    EXPECT_EQ(error(StaSpiceSimulator::HSPICE, head), "STA-SPC-007 there are no measurements");
    EXPECT_EQ(error(StaSpiceSimulator::HSPICE, "not a result\n1 2 3\n"), "STA-SPC-007 there are no measurements");
}

TEST(SpiceResults, Spectre)
{
    const std::string text = R"(date                : 1:02:03 PM, Mon Jan 5, 2026
design              : a deck
simulator           : spectre
flags = 3

Measurement Name   :  transient1
Analysis Type      :  tran
d_ok                  =  7.34478e-11 
d_bad                 =  failed
Measurement Name   :  transient2
Analysis Type      :  tran
d_ok                  =  8e-11
)";
    EXPECT_EQ(parsed(StaSpiceSimulator::SPECTRE, text), (std::vector<Measurements>{{{"d_ok", 7.34478e-11}, {"d_bad", std::nullopt}}, {{"d_ok", 8e-11}}}));
}

// What isn't a number is no measurement: a comparison with it would mean nothing.
TEST(SpiceResults, NotANumberIsAFailure)
{
    EXPECT_EQ(parsed(StaSpiceSimulator::XYCE, "A = nan\nB = -inf\nC = +1e-12\nD = 1e-400\nE = 1E400\n"),
              (std::vector<Measurements>{{{"a", std::nullopt}, {"b", std::nullopt}, {"c", 1e-12}, {"d", 0.0}, {"e", std::nullopt}}}));
}

TEST(SpiceResults, WhereEachSimulatorWritesThem)
{
    EXPECT_EQ(results_file(StaSpiceSimulator::NGSPICE, "/r/p.1.sp", "/r/p.log"), "/r/p.log");
    EXPECT_EQ(results_file(StaSpiceSimulator::XYCE, "/r/p.1.sp", "/r/p.log"), "/r/p.1.sp.mt0");
    EXPECT_EQ(results_file(StaSpiceSimulator::HSPICE, "/r/p.1.sp", "/r/p.log"), "/r/p.1.mt0");
    EXPECT_EQ(results_file(StaSpiceSimulator::SPECTRE, "/r/p.1.sp", "/r/p.log"), "/r/p.1.measure");
}

TEST(SpiceResults, FromAFile)
{
    const std::string file = (std::filesystem::temp_directory_path() / std::format("sta_spice_results_{}.log", getpid())).string();
    const auto missing = read_results(StaSpiceSimulator::NGSPICE, file);
    ASSERT_FALSE(missing);
    EXPECT_EQ(missing.error().text, "can't read the simulator's results in " + file);
    std::ofstream(file) << ngspice_log;
    const auto read = read_results(StaSpiceSimulator::NGSPICE, file);
    ASSERT_TRUE(read) << read.error().text;
    EXPECT_EQ(read->front().size(), 5u);
    std::ofstream(file) << "nothing\n";
    const auto empty = read_results(StaSpiceSimulator::NGSPICE, file);
    ASSERT_FALSE(empty);
    EXPECT_EQ(empty.error().text, file + ": there are no measurements");
    std::filesystem::remove(file);
}
