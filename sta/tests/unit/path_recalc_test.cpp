// Paths timed again on their own (STA-114, plan §5.9.5): one by hand; never worse than in the
// graph, whatever delays and derates there are; the worst found the same as by timing every path; what
// stays as it was; the limit; and what the reports and snapshots have of it.

#include "moment_library.hpp"
#include "check_fixture.hpp"
#include "current_library.hpp"
#include "path_listing.hpp"

#include "delaycalc/explain.hpp"
#include "report/paths.hpp"
#include "results/snapshot.hpp"
#include "search/path_recalc.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
    using namespace sta::test;
    using Args = std::vector<std::string>;
    constexpr std::size_t every = 1000000;

    // A slow way and a fast one into a gate: what comes after it has the slow one's transition.
    const char *const two_ways = R"(
module ways (clk, d, e, q, y);
  input clk, d, e;
  output q, y;
  wire a, b, s, n, m;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  DFF_X1 r2 (.D(e), .CK(clk), .Q(s));
  BUF_X1 u0 (.A(a), .Z(b));
  NAND2_X1 g (.A(b), .B(s), .Z(n));
  INV_X1 u1 (.A(n), .Z(m));
  DFF_X1 r3 (.D(m), .CK(clk), .Q(q));
  BUF_X1 o (.A(m), .Z(y));
endmodule
)";

    struct Again : Checks
    {
        using Checks::Checks;

        // Every path timed again, or none.
        std::vector<TimingPath> all(Recalc recalc = Recalc::listed)
        {
            return find_paths(slacks(), {.max_paths = every, .nworst = every, .recalc = recalc});
        }
        std::string report(const Args &args)
        {
            const le::ext::ReadView view = session.read();
            const auto text = sta::report::report_paths(*engine, view, args, "2026-01-02 03:04:05");
            EXPECT_TRUE(text) << (text ? "" : text.error().text);
            return text.value_or("");
        }
        std::string refused(const Args &args)
        {
            const le::ext::ReadView view = session.read();
            const auto text = sta::report::report_paths(*engine, view, args, "2026-01-02 03:04:05");
            return text ? "" : text.error().id;
        }
        le::StaSnapshotId run(const Args &args)
        {
            le::ext::ExtensionContext ctx{session.handle(), "sta"};
            const auto made = sta::results::run(ctx, *engine, args);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            return made.value_or(le::StaSnapshotId{});
        }
        using Checks::run;
        std::string message(std::string_view id)
        {
            std::string out;
            for (const std::string &line : engine->messages().take_output())
                if (line.contains(id))
                    out = line;
            return out;
        }
    };

    // What makes two paths the same.
    auto key(const TimingPath &p)
    {
        std::vector<std::tuple<VertexId, int, EdgeId>> points;
        for (const PathPoint &x : p.points)
            points.emplace_back(x.vertex, x.rf, x.edge);
        return std::tuple(p.check.mm, p.check.group, p.check.launch, p.check.clock, p.check.clock_edge, p.check.kind, p.check.against, points);
    }

    // The worst by timing every path again, against the search for them.
    void compare_worst(Again &f, const std::string &what)
    {
        SCOPED_TRACE(what);
        const std::vector<TimingPath> listed = f.all();
        ASSERT_FALSE(listed.empty());
        for (const auto &[max_paths, nworst] : std::vector<std::pair<std::size_t, std::size_t>>{{1, 1}, {7, 2}, {every, 1}, {40, every}, {every, every}})
            for (const bool unique : {false, true})
            {
                SCOPED_TRACE(std::format("{} {} {}", max_paths, nworst, unique));
                std::vector<const TimingPath *> order;
                for (const TimingPath &p : listed)
                    order.push_back(&p);
                std::ranges::stable_sort(order, {}, [](const TimingPath *p) { return std::tuple(p->check.mm == late ? 0 : 1, p->check.group, p->slack()); });
                std::map<std::pair<int, int>, std::size_t> per_group;
                std::map<std::tuple<int, int, VertexId>, std::size_t> per_endpoint;
                std::map<std::pair<int, int>, std::set<std::vector<VertexId>>> seen;
                std::vector<double> expected;
                for (const TimingPath *p : order)
                {
                    const std::pair group{p->check.mm, p->check.group};
                    std::vector<VertexId> pins;
                    for (const PathPoint &x : p->points)
                        pins.push_back(x.vertex);
                    auto &n = per_endpoint[{p->check.mm, p->check.group, p->check.endpoint}];
                    if (per_group[group] == max_paths || n == nworst || (unique && !seen[group].insert(pins).second))
                        continue;
                    ++per_group[group];
                    ++n;
                    expected.push_back(p->slack());
                }
                sta::util::MessageLog log;
                const auto found = find_paths(*f.timed, {.max_paths = max_paths, .nworst = nworst, .unique_pins = unique, .recalc = Recalc::worst}, nullptr, &log);
                EXPECT_TRUE(log.counts().empty());
                ASSERT_EQ(found.size(), expected.size());
                for (std::size_t i = 0; i < found.size(); ++i)
                    EXPECT_NEAR(found[i].slack(), expected[i], 1e-20) << i;
            }
    }

    // Never worse than in the graph; how many got better.
    std::size_t none_worse(Again &f)
    {
        std::map<decltype(key(TimingPath{})), double> before;
        for (const TimingPath &p : f.all(Recalc::off))
        {
            EXPECT_FALSE(p.slack_before);
            before[key(p)] = p.slack();
        }
        std::size_t better = 0;
        const auto again = f.all();
        EXPECT_EQ(again.size(), before.size());
        for (const TimingPath &p : again)
        {
            const auto at = before.find(key(p));
            if (at == before.end() || !p.slack_before)
            {
                ADD_FAILURE() << "another path, or not timed again";
                continue;
            }
            EXPECT_NEAR(*p.slack_before, at->second, 1e-20);
            EXPECT_GE(p.slack(), *p.slack_before - 1e-20);
            better += p.slack() > *p.slack_before + 1e-15;
            for (std::size_t i = 1; i < p.points.size(); ++i)
                EXPECT_NEAR(p.points[i].arrival - p.points[i - 1].arrival, p.points[i].incr, 1e-20);
        }
        return better;
    }
}

// Down the fast way: each delay with the transition that way really has.
TEST(PathRecalc, ByHand)
{
    Again f("ways", two_ways);
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_transition 0.05 [get_ports clk]", "set_load 0.03 [get_nets b]"});
    const Slacks &s = f.slacks();
    const DelayCalc &d = *s.arrivals().clocks().delays_ptr();
    std::size_t faster = 0;
    for (const TimingPath &p : f.all())
    {
        double slew = p.points.front().slew, arrival = p.points.front().arrival;
        EXPECT_EQ(slew, d.slew(p.points.front().vertex, p.check.mm, p.points.front().rf));
        for (std::size_t i = 1; i < p.points.size(); ++i)
        {
            const PathPoint &x = p.points[i];
            if (s.arrivals().graph().edges()[x.edge].kind != sta::graph::EdgeKind::net) // (nets have no resistance)
            {
                const auto c = d.cell_case(x.edge, p.check.mm, p.points[i - 1].rf, x.rf, slew);
                ASSERT_TRUE(c);
                arrival += c->delay;
                slew = c->slew;
            }
            expect_near(x.arrival, arrival);
            expect_near(x.slew, slew);
            faster += x.slew < d.slew(x.vertex, late, x.rf) * 0.99 && p.check.mm == late;
        }
        expect_near(p.check.arrival, arrival);
        if (p.check.check != sta::graph::none)
        {
            // A check that its own transition would make longer keeps the graph's.
            const auto value = [&](double of) { return s.library_check(p.check.check, p.check.mm, p.check.rf, p.check.clock_rf, of).value; };
            expect_near(p.check.value, std::min(value(slew), value(d.slew(p.points.back().vertex, p.check.mm, p.points.back().rf))));
            expect_near(p.slack(), p.check.mm == late ? 1 * ns - p.check.value - arrival : arrival - p.check.value);
        }
    }
    EXPECT_GT(faster, 0u);
    EXPECT_GT(none_worse(f), 0u);
    compare_worst(f, "worst");
}

// Every kind of delay, derate and check.
TEST(PathRecalc, WorstIsTheWorstOfAll)
{
    const std::vector<std::pair<std::string, std::function<void(Again &)>>> with{
        {"plain", [](Again &) {}},
        {"derates", [](Again &f) { f.sdc({"set_timing_derate -late 1.1", "set_timing_derate -early 0.8", "set_timing_derate -late -increment 0.005 [get_cells g1]"}); }},
        {"statistical", [](Again &f) { f.vary_all(); }},
        {"moments", [](Again &f) { f.vary_all(); }},
        {"depth",
         [](Again &f)
         {
             f.option("aocv_enabled", "true");
             le::ext::WriteView view = f.session.write("table");
             const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
             ASSERT_TRUE(view.create_sta_depth_derate({.corner = corner, .early_late = le::StaEarlyLate::LATE, .depths = {1, 2, 6}, .values = {1.4, 1.2, 1.05}}));
             ASSERT_TRUE(view.create_sta_depth_derate({.corner = corner, .early_late = le::StaEarlyLate::EARLY, .depths = {1, 2, 6}, .values = {0.6, 0.8, 0.95}}));
         }},
        {"no credit", [](Again &f) { f.option("shared_clock_credit", "false"); }},
        {"overrides",
         [](Again &f)
         {
             le::ext::WriteView view = f.session.write("override");
             const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
             ASSERT_TRUE(view.create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::CELL, .from = pin("g2/B"), .to = pin("g2/Z"), .value = 0.2 * ns}));
             ASSERT_TRUE(view.create_sta_transition_override({.scenario = f.scenario, .pin = pin("x1/Z"), .value = 0.15 * ns}));
         }},
    };
    for (const auto &[what, set] : with)
        for (const bool currents : {false, true})
        {
            SCOPED_TRACE(what + (currents ? ", currents" : ""));
            const std::string library = what == "moments" ? with_moments(standard_library(), 0.15) : standard_library();
            Again f("web", web, {currents ? with_currents(library) : library});
            constrain(f);
            if (currents)
                f.option("delay_calc_model", "ccs");
            f.sdc({"set_load 0.04 [get_nets n2]", "set_input_transition 0.3 [get_ports b]"});
            set(f);
            EXPECT_GT(none_worse(f), 20u);
            compare_worst(f, "worst");
        }
}

// Data that waits for a latch to open: what was borrowed before the latch stays.
TEST(PathRecalc, Latches)
{
    Again f("late", R"(
module late (clk, d, e, q);
  input clk, d, e;
  output q;
  wire w, a, b, c, g;
  BUF_X1 u (.A(d), .Z(w));
  LATCH_X1 l (.D(w), .G(clk), .Q(a));
  NAND2_X1 n (.A(a), .B(e), .Z(b));
  INV_X1 i (.A(b), .Z(c));
  LATCH_X1 m (.D(c), .G(clk), .Q(g));
  DFF_X1 r (.D(g), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]", "set_input_delay 3 -clock clk -clock_fall [get_ports d]", "set_input_delay 1 -clock clk [get_ports e]",
           "set_input_transition 0.6 [get_ports e]", "set_max_time_borrow 0.5 [get_cells m]"});
    EXPECT_GT(none_worse(f), 0u);
    compare_worst(f, "worst");
    std::map<decltype(key(TimingPath{})), double> before;
    std::size_t borrowed = 0;
    for (const TimingPath &p : f.all(Recalc::off))
        before[key(p)] = p.borrowed;
    for (const TimingPath &p : f.all())
    {
        EXPECT_EQ(p.borrowed, before.at(key(p)));
        borrowed += p.borrowed > 0;
    }
    EXPECT_GT(borrowed, 0u);
}

// A path that has the worst transition everywhere keeps every bit of its time.
TEST(PathRecalc, NothingToGain)
{
    Again f("chain");
    f.sdc({"create_clock -name v -period 10", "set_input_delay 1 -clock v [get_ports in]", "set_output_delay 1 -clock v [get_ports out]"});
    const auto before = f.all(Recalc::off), after = f.all();
    ASSERT_EQ(before.size(), after.size());
    ASSERT_FALSE(before.empty());
    const auto worst = std::ranges::find_if(before, [](const TimingPath &p) { return p.check.mm == late; });
    const auto same = std::ranges::find_if(after, [&](const TimingPath &p) { return key(p) == key(*worst); });
    ASSERT_NE(same, after.end());
    EXPECT_EQ(same->slack(), worst->slack());
    for (std::size_t i = 0; i < worst->points.size(); ++i)
    {
        EXPECT_EQ(same->points[i].arrival, worst->points[i].arrival);
        EXPECT_FALSE(same->points[i].own.given());
    }
}

TEST(PathRecalc, GivesUpAndSaysSo)
{
    Again f("web", web);
    constrain(f);
    f.sdc({"set_load 0.04 [get_nets n2]", "set_input_transition 0.3 [get_ports b]"});
    const Slacks &s = f.slacks();
    sta::util::MessageLog log;
    const auto sure = find_paths(s, {.max_paths = every, .recalc = Recalc::worst}, nullptr, &log);
    EXPECT_TRUE(log.counts().empty());
    const auto limited = find_paths(s, {.max_paths = every, .recalc = Recalc::worst, .recalc_limit = 1}, nullptr, &log);
    ASSERT_EQ(log.counts().size(), 1u);
    EXPECT_EQ(log.counts().front().id, "STA-SRC-034");
    // Every endpoint still has a path: its worst before.
    ASSERT_EQ(limited.size(), sure.size());
    std::map<std::tuple<int, int, VertexId>, double> best;
    for (const TimingPath &p : sure)
        best[{p.check.mm, p.check.group, p.check.endpoint}] = p.slack();
    for (const TimingPath &p : limited)
        EXPECT_GE(p.slack(), best.at({p.check.mm, p.check.group, p.check.endpoint}) - 1e-20);
    EXPECT_NE(log.counts().front().first_text.find("path_recalc_limit"), std::string::npos);
}

// By the slack it has afterwards, with worst; those that were below it, with listed.
TEST(PathRecalc, SlackLimits)
{
    Again f("ways", two_ways);
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_load 0.03 [get_nets b]"});
    const auto all = f.all();
    std::vector<double> slacks;
    for (const TimingPath &p : all)
        slacks.push_back(p.slack());
    std::ranges::sort(slacks);
    const double middle = slacks[slacks.size() / 2] + 1e-18;
    const std::size_t below = static_cast<std::size_t>(std::ranges::count_if(slacks, [&](double x) { return x < middle; }));
    for (const Recalc recalc : {Recalc::listed, Recalc::worst})
        EXPECT_EQ(find_paths(*f.timed, {.max_paths = every, .nworst = every, .slack_lesser_than = middle, .recalc = recalc}).size(), below);
    EXPECT_EQ(find_paths(*f.timed, {.max_paths = every, .nworst = every, .slack_greater_than = middle, .recalc = Recalc::worst}).size(), all.size() - below);
}

TEST(PathRecalc, Report)
{
    Again f("ways", two_ways);
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_load 0.03 [get_nets b]"});
    const Args args{"-to", "r3/D", "-check", "setup", "-count", "50", "-per_endpoint", "50", "-digits", "6"};
    const auto with = [&](Args more)
    {
        more.insert(more.begin(), args.begin(), args.end());
        return f.report(more);
    };
    const std::string off = with({}), listed = with({"-path_recalc", "listed"});
    EXPECT_FALSE(off.contains("with its own transitions")) << off;
    EXPECT_TRUE(listed.contains("with its own transitions")) << listed;
    // The option does the same, and the flag wins over it.
    f.option("path_recalc", "listed");
    const auto body = [](const std::string &text) { return text.substr(text.find("\nPath 0")); };
    EXPECT_EQ(body(with({})), body(listed));
    EXPECT_EQ(body(with({"-path_recalc", "off"})), body(off));
    EXPECT_TRUE(with({"-list"}).contains("Before"));
    EXPECT_FALSE(with({"-list", "-path_recalc", "off"}).contains("Before"));
    f.option("path_recalc_limit", "1");
    with({"-path_recalc", "worst"});
    EXPECT_NE(f.message("STA-SRC-034"), "");
    EXPECT_EQ(f.refused({"-path_recalc", "path"}), "STA-RPT-001");
}

// What a snapshot has of it: both slacks, the calculations with the path's own transitions, and
// violations and summaries as in the graph.
TEST(PathRecalc, Stored)
{
    Again f("ways", two_ways);
    f.sdc({"create_clock -name clk -period 0.3 [get_ports clk]", "set_load 0.03 [get_nets b]"});
    const Args args{"-count", "50", "-per_endpoint", "50", "-digits", "6"};
    const auto snapshot = f.run({"-count", "50", "-per_endpoint", "50", "-delay_calculation", "-path_recalc", "worst", "-keep"}), plain = f.run({"-count", "50", "-per_endpoint", "50", "-keep"});
    const std::string live = f.report({"-count", "50", "-per_endpoint", "50", "-digits", "6", "-path_recalc", "worst"});
    const std::string stored = f.report({"-stored", f.session.read().format_token(snapshot), "-digits", "6"});
    const auto body = [](const std::string &text) { return text.substr(text.find("\nPath 0")); };
    EXPECT_EQ(body(stored), body(live));

    const le::ext::ReadView view = f.session.read();
    const le::Root &root = view.root();
    EXPECT_EQ(root.get_sta_snapshot(snapshot)->path_recalc, le::StaPathRecalc::WORST);
    EXPECT_EQ(root.get_sta_snapshot(plain)->path_recalc, le::StaPathRecalc::OFF);
    std::size_t better = 0, own = 0;
    for (const le::StaPathId id : root.get_sta_snapshot_paths(snapshot))
    {
        const le::StaPathData &p = *root.get_sta_path(id);
        ASSERT_TRUE(p.graph_slack);
        better += p.slack > *p.graph_slack + 1e-15;
        double before = 0;
        for (const le::StaPathStepId step : root.get_sta_path_steps(id))
        {
            const le::StaPathStepData &x = *root.get_sta_path_step(step);
            if (const le::StaDelayCalculationData *c = root.get_sta_delay_calculation(root.get_sta_path_step_delay_calculation(step)))
            {
                EXPECT_NEAR(c->delay, x.delay, 1e-18);
                EXPECT_NEAR(c->input_slew, before, 1e-18);
                ++own;
            }
            before = x.slew;
        }
    }
    EXPECT_GT(better, 0u);
    EXPECT_GT(own, 0u);
    for (const le::StaPathId id : root.get_sta_snapshot_paths(plain))
        EXPECT_FALSE(root.get_sta_path(id)->graph_slack);

    // The same endpoints fail, each with its worst path in the graph.
    const auto a = root.get_sta_snapshot_violations(snapshot), b = root.get_sta_snapshot_violations(plain);
    ASSERT_EQ(a.size(), b.size());
    ASSERT_FALSE(a.empty());
    std::size_t linked = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        const le::StaViolationData &x = *root.get_sta_violation(a[i]), &y = *root.get_sta_violation(b[i]);
        EXPECT_EQ(x.slack, y.slack);
        EXPECT_EQ(x.name, y.name);
        if (const le::StaPathData *p = root.get_sta_path(x.path))
        {
            EXPECT_NEAR(*p->graph_slack, 1e-9 * x.slack, 1e-15);
            ++linked;
        }
    }
    EXPECT_GT(linked, 0u);
}

// What a path's own derates come from is kept with the graph's: each part of it changes alone, some
// without any change to the graph's derates, and a new engine finds the same.
TEST(PathRecalc, FollowsWhatOwnDeratesComeFrom)
{
    // Two ways to x, of two and four cells: x has the depth of the first, and the box around both.
    Again f("deep", R"(
module deep (clk, d, q);
  input clk, d;
  output q;
  wire a, b, c, e;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  INV_X1 u1 (.A(a), .Z(b));
  INV_X1 u2 (.A(b), .Z(c));
  NAND2_X1 x (.A(a), .B(c), .Z(e));
  DFF_X1 r2 (.D(e), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]"});
    f.option("aocv_enabled", "true");
    const auto at = [](int x, int y) { return le::Point{1000 * x, 1000 * y}; };
    le::StaDepthDerateId table, named;
    std::map<std::string, le::PlacementId> placed;
    {
        le::ext::WriteView view = f.session.write("derates");
        const auto corner = view.root().get_sta_scenario(f.scenario)->corner;
        const auto made = view.create_sta_depth_derate({.corner = corner, .early_late = le::StaEarlyLate::LATE, .depths = {1, 2, 4}, .distances = {0, 100}, .values = {1.5, 1.7, 1.3, 1.5, 1.1, 1.3}});
        ASSERT_TRUE(made) << made.error();
        table = *made;
        const auto of_x = view.create_sta_depth_derate({.corner = corner, .cells = {"NAND2_X1"}, .early_late = le::StaEarlyLate::LATE, .depths = {1, 2, 4}, .distances = {0, 100}, .values = {1.6, 1.8, 1.4, 1.6, 1.2, 1.4}});
        ASSERT_TRUE(of_x) << of_x.error();
        named = *of_x;
        const auto layout = view.create_layout({.design = f.top});
        ASSERT_TRUE(layout);
        for (const auto &[cell, where] : std::vector<std::pair<std::string, le::Point>>{{"r1", at(0, 0)}, {"u1", at(30, 40)}, {"u2", at(5, 5)}, {"x", at(10, 0)}, {"r2", at(20, 0)}})
        {
            const auto placement = view.create_placement({.layout = *layout,
                                                          .name = cell,
                                                          .reference_design = view.root().get_instance(view.root().get_instance_by_name(f.schematic, cell))->reference_design,
                                                          .physical_only = false,
                                                          .placement_status = le::PlacementStatus::PLACED,
                                                          .location = where});
            ASSERT_TRUE(placement);
            placed[cell] = *placement;
        }
    }
    const auto see = [&](Recalc recalc)
    {
        std::vector<double> out;
        for (const TimingPath &p : f.all(recalc))
            out.push_back(p.slack());
        return out;
    };
    const std::vector<double> graph = see(Recalc::off), own = see(Recalc::listed);
    EXPECT_FALSE(graph == own);
    const auto follows = [&](const char *what, bool same_graph, const std::function<void()> &change)
    {
        SCOPED_TRACE(what);
        change();
        const std::vector<double> kept = see(Recalc::listed);
        EXPECT_FALSE(kept == own);
        EXPECT_EQ(see(Recalc::off) == graph, same_graph);
        const auto engine = std::exchange(f.engine, std::make_shared<sta::Engine>(f.ctx.other("liberty").value()));
        EXPECT_TRUE(see(Recalc::listed) == kept);
        f.engine = engine;
        f.undo();
        EXPECT_TRUE(see(Recalc::listed) == own);
    };
    const auto edit = [&](const std::function<void(le::ext::WriteView &)> &body)
    {
        return [&f, body]
        {
            le::ext::WriteView view = f.session.write("edit");
            body(view);
        };
    };
    // Only the longer way on its own has x at the depth of 4.
    follows("a table's value", true, edit([&](auto &view) { ASSERT_TRUE(view.update_sta_depth_derate(named, {.values = std::vector<double>{1.6, 1.8, 1.4, 1.6, 1.25, 1.45}})); }));
    follows("a deleted table", false, edit([&](auto &view) { ASSERT_TRUE(view.delete_sta_depth_derate(table)); }));
    // Inside the box of both ways, which the graph has.
    follows("a location", true, edit([&](auto &view) { ASSERT_TRUE(view.update_placement(placed.at("x"), {.location = at(10, 15)})); }));
    follows("a deleted location", true, edit([&](auto &view) { ASSERT_TRUE(view.delete_placement(placed.at("r2"))); }));
    follows("the database unit", false, edit([&](auto &view) { ASSERT_TRUE(view.create_technology({.database_units_microns = 2000})); }));
    follows("a guardband", false, [&] { f.sdc({"set_timing_derate -late -aocvm_guardband 1.1 [get_cells x]"}); });
    follows("an increment", false, [&] { f.sdc({"set_timing_derate -late -increment 0.1 [get_cells x]"}); });
    // Without a location the default distance counts.
    {
        le::ext::WriteView view = f.session.write("lift");
        for (const auto &[cell, id] : placed)
        {
            if (!cell.starts_with("u"))
            {
                ASSERT_TRUE(view.delete_placement(id));
            }
        }
    }
    const std::vector<double> lifted = see(Recalc::listed), lifted_graph = see(Recalc::off);
    f.option("aocv_default_distance", "20");
    EXPECT_TRUE(see(Recalc::off) == lifted_graph); // every cell shares a way with u1 and u2
    EXPECT_FALSE(see(Recalc::listed) == lifted);
    f.undo();
    EXPECT_TRUE(see(Recalc::listed) == lifted);
}

// The same with one thread and with many.
TEST(PathRecalc, SameWithThreads)
{
    Again f("web", web);
    constrain(f);
    const Slacks &s = f.slacks();
    sta::util::Executor many(4);
    const PathQuery q{.max_paths = every, .nworst = 4, .recalc = Recalc::worst};
    const auto a = find_paths(s, q), b = find_paths(s, q, &many);
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        EXPECT_EQ(a[i].slack(), b[i].slack());
        EXPECT_EQ(key(a[i]), key(b[i]));
    }
}
