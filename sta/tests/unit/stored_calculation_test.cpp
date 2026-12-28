// The delay calculations sta_run -delay_calculation stores (STA-072): on every step whose
// delay is an arc's, and the same as sta_explain_delay says.

#include "check_fixture.hpp"
#include "rows_fixture.hpp"

#include "report/delay_calculation.hpp"
#include "results/snapshot.hpp"

#include <gtest/gtest.h>

#include <format>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    using namespace sta::test;
    using Args = std::vector<std::string>;

    struct Counts
    {
        std::size_t data = 0, clock = 0, none_on_clock = 0, resistive = 0, elmore = 0, disturbed = 0, small = 0, extrapolated = 0;
    };

    // Compares every calculation of the last snapshot with the report of its two pins.
    class Comparison
    {
    public:
        Comparison(sta::Engine &engine, const le::ext::ReadView &view, le::StaScenarioId scenario)
            : root_(view.root()), delays_(*engine.delay_calc(view, scenario)), crosstalk_(*engine.crosstalk_details(view, scenario))
        {
        }

        Counts all(le::StaSnapshotId snapshot)
        {
            for (const le::StaPathId id : root_.get_sta_snapshot_paths(snapshot))
            {
                const le::StaPathData &p = *root_.get_sta_path(id);
                SCOPED_TRACE(std::format("{} to {}, {}", p.start, p.end, p.check == le::StaPathCheck::SETUP ? "setup" : "hold"));
                const int mm = p.check == le::StaPathCheck::SETUP ? late : early;
                const int start_mm = p.start_type == le::StaPathStart::LATCH ? early : mm;
                counts_.data += steps(root_.get_sta_path_steps(id), mm, true);
                counts_.clock += steps(root_.get_sta_path_start_clock_steps(id), start_mm, false);
                counts_.clock += steps(root_.get_sta_path_end_clock_steps(id), 1 - mm, false);
                counts_.clock += steps(root_.get_sta_path_start_master_steps(id), start_mm, false);
                counts_.clock += steps(root_.get_sta_path_end_master_steps(id), 1 - mm, false);
            }
            return counts_;
        }

    private:
        const le::Root &root_;
        std::shared_ptr<const DelayCalc> delays_;
        sta::si::CaseDetails crosstalk_;
        std::map<std::tuple<std::string, std::string, int>, std::string> reports_;
        Counts counts_;

        static const char *name(le::StaRiseFall rf) { return rf == le::StaRiseFall::FALL ? "fall" : "rise"; }
        static std::string time(double s) { return std::format("{:.9f} ns", s / ns); }

        const std::string &report(const std::string &from, const std::string &to, int mm)
        {
            const auto [at, fresh] = reports_.try_emplace({from, to, mm});
            if (fresh)
            {
                const auto &n = delays_->graph().netlist();
                const auto text = sta::report::delay_calculation(*delays_, n.find_pin(from), n.find_pin(to), {.min_max = mm, .digits = 9, .crosstalk = crosstalk_});
                EXPECT_TRUE(text) << (text ? "" : text.error().text);
                at->second = text.value_or("");
            }
            return at->second;
        }

        std::size_t steps(const std::vector<le::StaPathStepId> &ids, int mm, bool data)
        {
            std::size_t found = 0;
            for (std::size_t i = 0; i < ids.size(); ++i)
            {
                const le::StaPathStepData &step = *root_.get_sta_path_step(ids[i]);
                const auto calculation = root_.get_sta_path_step_delay_calculation(ids[i]);
                if (!calculation.valid())
                {
                    EXPECT_FALSE(data && i > 0) << step.name << " has none";
                    counts_.none_on_clock += !data && i > 0;
                    continue;
                }
                EXPECT_GT(i, 0u);
                ++found;
                const le::StaPathStepData &before = *root_.get_sta_path_step(ids[i - 1]);
                const le::StaDelayCalculationData &c = *root_.get_sta_delay_calculation(calculation);
                SCOPED_TRACE(std::format("{} {} to {} {}", before.name, name(before.rf), step.name, name(step.rf)));
                EXPECT_EQ(c.from_rf, before.rf);
                if (!step.overridden && step.crosstalk == 0)
                    EXPECT_NEAR(step.delay - step.ideal_latency, c.delay * step.derate, 1e-19);
                compare(c, root_.get_sta_delay_calculation_neighbours(calculation), step.through_cell, before, step, mm);
            }
            return found;
        }

        void compare(const le::StaDelayCalculationData &c, const std::vector<le::StaDelayNeighbourId> &neighbours, bool cell, const le::StaPathStepData &before,
                     const le::StaPathStepData &step, int mm)
        {
            const std::string &text = report(before.name, step.name, mm);
            std::vector<std::string> has;
            if (cell)
            {
                has = {std::format("{} {} -> {} {}\n", before.name, name(before.rf), step.name, name(step.rf)), "Input transition: " + time(c.input_slew),
                       "    Delay: " + time(c.delay), "Output transition: " + time(c.slew), std::format("{:.9f} pF", c.load / pf),
                       std::format("Driver resistance: {:.9f} kohm", c.driver_resistance / 1000)};
                if (c.wire_resistance > 0)
                {
                    ++counts_.resistive;
                    has.push_back(std::format("{:.9f} pF near, {:.9f} kohm, {:.9f} pF far", c.load_near / pf, c.wire_resistance / 1000, c.load_far / pf));
                    has.push_back(std::format("for the delay: {:.9f} pF ({} passes)", c.delay_capacitance / pf, c.delay_passes));
                    has.push_back(std::format("for the transition: {:.9f} pF ({} passes)", c.slew_capacitance / pf, c.slew_passes));
                }
                else
                {
                    has.push_back("no wire resistance");
                    EXPECT_EQ(c.load_near, c.load);
                    EXPECT_EQ(c.delay_capacitance, c.load);
                }
                EXPECT_FALSE(c.elmore);
                EXPECT_TRUE(neighbours.empty());
                EXPECT_TRUE(text.contains(std::format("  {}, ", c.arc))) << c.arc << "\n" << text;
                if (!c.when.empty())
                    EXPECT_TRUE(text.contains(", when " + c.when)) << text;
            }
            else
            {
                has = {std::format("{} -> {} {}\n", before.name, step.name, name(step.rf)), "Driver transition: " + time(c.input_slew), "    Delay: " + time(c.delay),
                       "Load transition: " + time(c.slew)};
                EXPECT_EQ(c.arc, "");
                EXPECT_EQ(c.load, 0);
                if (c.elmore)
                {
                    ++counts_.elmore;
                    has.push_back("Elmore delay: " + time(*c.elmore));
                    has.push_back("Wire response: " + c.wire_response);
                }
                if (!neighbours.empty())
                {
                    ++counts_.disturbed;
                    has.push_back(std::format("Added by crosstalk: {} to the delay, {} to the transition", time(c.crosstalk_delay), time(c.crosstalk_slew)));
                }
                double before_it = 1e9;
                for (const le::StaDelayNeighbourId id : neighbours)
                {
                    const le::StaDelayNeighbourData &n = *root_.get_sta_delay_neighbour(id);
                    EXPECT_LE(n.noise, before_it);
                    before_it = n.noise;
                    has.push_back(std::format("coupling {:.9f} pF, noise up to {:.1f}% of the swing, {}", n.coupling / pf, n.noise * 100,
                                              n.start ? std::format("worst when it starts {}", time(std::abs(*n.start))) : "never during this transition"));
                    EXPECT_EQ(n.net_name.empty(), !n.net.id.valid());
                    const bool small = n.net_name.empty() && n.net_count > 0;
                    counts_.small += small ? n.net_count : 0;
                    if (!small)
                        EXPECT_EQ(n.net_count, n.net_name.empty() ? 0 : 1);
                    const std::string name = small ? std::format("{} small neighbour{}{}", n.net_count, n.net_count == 1 ? "" : "s", n.start ? ", by chance" : "") : n.net_name.empty() ? "Unknown neighbours" : n.net_name;
                    EXPECT_TRUE(text.contains(name + " ")) << text;
                }
            }
            counts_.extrapolated += c.extrapolated;
            EXPECT_TRUE(c.settled);
            // A pair of pins can have several arcs: one of them is this.
            const std::string start = "  " + has.front();
            std::string seen;
            for (std::size_t at = text.find(start); at != std::string::npos; at = text.find(start, at + 1))
            {
                std::size_t end = at;
                do
                    end = text.find('\n', end) + 1;
                while (text.compare(end, 4, "    ") == 0);
                const std::string block = text.substr(at, end - at);
                if (std::ranges::all_of(has, [&](const std::string &x) { return block.contains(x); }) && block.contains("(extrapolated)") == c.extrapolated)
                    return;
                seen += block;
            }
            std::string wanted;
            for (const std::string &x : has)
                wanted += x + "\n";
            ADD_FAILURE() << "none of\n" << seen << "has all of\n" << wanted;
        }
    };

    template <typename Fixture>
    le::StaSnapshotId update(Fixture &f, Args args)
    {
        const auto made = sta::results::run(f.ctx, *f.engine, args);
        EXPECT_TRUE(made) << (made ? "" : made.error().text);
        return made.value_or(le::StaSnapshotId{});
    }
    template <typename Fixture>
    Counts compare(Fixture &f, Args args = {"-check", "both", "-count", "40", "-per_endpoint", "4"})
    {
        args.push_back("-delay_calculation");
        const le::StaSnapshotId id = update(f, args);
        const le::ext::ReadView view = f.session.read();
        return Comparison(*f.engine, view, f.scenario).all(id);
    }
    std::pair<std::size_t, std::size_t> objects(const le::ext::ReadView &view)
    {
        std::pair<std::size_t, std::size_t> n;
        view.root().for_each_sta_delay_calculation_id([&](auto) { ++n.first; });
        view.root().for_each_sta_delay_neighbour_id([&](auto) { ++n.second; });
        return n;
    }
}

TEST(StoredCalculation, OnEveryStep)
{
    Checks f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.2 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]",
           "set_output_delay 0.3 -clock clk [get_ports out]", "set_timing_derate -late 1.07", "set_timing_derate -early 0.93", "set_input_transition 0.05 [all_inputs]"});
    // An ideal clock's network has no delays.
    const Counts ideal = compare(f);
    EXPECT_GT(ideal.data, 10u);
    EXPECT_EQ(ideal.clock, 0u);
    EXPECT_GT(ideal.none_on_clock, 0u);
    f.sdc({"set_propagated_clock clk"});
    const Counts real = compare(f);
    EXPECT_GT(real.clock, 10u);
    EXPECT_EQ(real.none_on_clock, 0u);
    // Within the tables, and far more than they go to.
    f.sdc({"set_load 0.01 [get_ports out]"});
    EXPECT_EQ(compare(f).extrapolated, 0u);
    f.sdc({"set_load 5 [get_ports out]"});
    EXPECT_GT(compare(f).extrapolated, 0u);
}

// Ideal and propagated masters of a generated clock, whose way goes through a register.
TEST(StoredCalculation, OnTheWayFromAMaster)
{
    for (const bool propagated : {false, true})
    {
        SCOPED_TRACE(propagated);
        Checks f("multiclock");
        f.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "create_clock -name clk_b -period 1.5 -waveform {0 0.6} [get_ports clk_b]",
               "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]", "set_clock_latency 0.3 [get_clocks clk_a]",
               "set_input_delay 0.1 -clock clk_a [concat [get_ports d] [get_ports sel]]", "set_output_delay 0.2 -clock clk_b [get_ports out]"});
        if (propagated)
            f.sdc({"set_propagated_clock [all_clocks]"});
        const Counts n = compare(f);
        EXPECT_EQ(n.clock > 0, propagated);
        EXPECT_EQ(n.none_on_clock == 0, propagated);
    }
}

TEST(StoredCalculation, ThroughLatches)
{
    Checks f("latchy");
    f.sdc({"create_clock -name clk -period 0.2 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_propagated_clock clk"});
    EXPECT_GT(compare(f).clock, 0u);
}

TEST(StoredCalculation, WithRcAndCrosstalk)
{
    Rows f;
    f.sdc({"set_output_delay 1 -clock c [all_outputs]"});
    const Counts quiet = compare(f);
    EXPECT_GT(quiet.resistive, 0u);
    EXPECT_GT(quiet.elmore, 0u);
    EXPECT_EQ(quiet.disturbed, 0u);
    f.option("crosstalk", "1");
    const Counts noisy = compare(f);
    EXPECT_GT(noisy.disturbed, 0u);
    EXPECT_EQ(noisy.elmore, quiet.elmore);
    {
        const le::ext::ReadView view = f.session.read();
        EXPECT_GT(objects(view).second, 0u);
    }
    // Neighbours nobody knows, and one that never switches then.
    f.at(1, 3);
    EXPECT_GT(compare(f).data, 0u);
    Rows unknown(false);
    unknown.sdc({"set_output_delay 1 -clock c [all_outputs]"});
    unknown.option("crosstalk", "1");
    EXPECT_GT(compare(unknown).disturbed, 0u);
}

// The small ones together, with how many they are.
TEST(StoredCalculation, WithSmallNeighbours)
{
    for (const std::size_t n : {1, 24})
    {
        SCOPED_TRACE(n);
        std::vector<double> farads(n + 1, 0.2);
        farads[0] = 3;
        Crowd f(farads);
        f.sdc({"set_output_delay 1 -clock c [get_ports ya]"});
        const Counts found = compare(f, {"-check", "setup", "-to", "ya"});
        EXPECT_EQ(found.small, n * found.disturbed);
        EXPECT_GT(found.small, 0u);
        // None that can switch then.
        f.sdc({"set_input_delay 5 -clock c [get_ports b*]", "set_input_delay 1.05 -clock c [get_ports b0]"});
        compare(f, {"-check", "setup", "-to", "ya"});
    }
}

TEST(StoredCalculation, WithOverrides)
{
    Checks f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.2 -clock clk [concat [get_ports a] [get_ports b]]"});
    const auto at = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
    {
        le::ext::WriteView view = f.session.write("override");
        ASSERT_TRUE(view.create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::CELL, .from = at("g2/A1"), .to = at("g2/Z"), .value = 0.1 * ns}));
        ASSERT_TRUE(view.create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::NET, .from = at("g2/Z"), .to = at("r3/D"), .add = true, .value = 0.02 * ns}));
    }
    EXPECT_GT(compare(f).data, 0u);
}

// Only when asked for, with paths, and gone with their snapshot. The rest is as without.
TEST(StoredCalculation, OnlyWhenAskedFor)
{
    Rows f;
    f.sdc({"set_output_delay 1 -clock c [all_outputs]"});
    f.option("crosstalk", "1");
    using Counted = std::pair<std::size_t, std::size_t>;
    const auto count = [&] { return objects(f.session.read()); };
    update(f, {});
    EXPECT_EQ(count(), Counted(0, 0));
    update(f, {"-delay_calculation"});
    const Counted with = count();
    EXPECT_GT(with.first, 0u);
    EXPECT_GT(with.second, 0u);
    update(f, {"-delay_calculation"});
    EXPECT_EQ(count(), with);
    const std::uint64_t version = f.engine->timing_version();
    update(f, {});
    EXPECT_EQ(count(), Counted(0, 0));
    EXPECT_EQ(f.engine->timing_version(), version);
    const auto refused = sta::results::run(f.ctx, *f.engine, Args{"-no_paths", "-delay_calculation"});
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().id, "STA-SDC-007");
}
