// Paths timed again on their own (STA-114, plan §5.9.5): one by hand; never worse than in the
// graph, whatever delays and derates there are; the worst found the same as by timing every path; what
// stays as it was; the limit; and what the reports and snapshots have of it.

#include "moment_library.hpp"
#include "check_fixture.hpp"
#include "current_library.hpp"
#include "path_listing.hpp"
#include "rows_fixture.hpp"

#include "delaycalc/explain.hpp"
#include "report/paths.hpp"
#include "results/snapshot.hpp"
#include "search/path_recalc.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <map>
#include <random>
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
        std::vector<TimingPath> all(Recalc recalc = Recalc::listed) { return find({.max_paths = every, .nworst = every, .recalc = recalc}); }
        std::vector<TimingPath> find(PathQuery q, sta::util::MessageLog *log = nullptr)
        {
            const Slacks &s = slacks();
            const le::ext::ReadView view = session.read();
            q.crosstalk = *engine->path_crosstalk(view, scenario);
            return find_paths(s, q, nullptr, log);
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
                const auto found = f.find({.max_paths = max_paths, .nworst = nworst, .unique_pins = unique, .recalc = Recalc::worst}, &log);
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

namespace
{
    // A fast way and a slow one through a gate to the net v, and the net g beside it.
    const char *const two_times = R"(
module times (clk, a, s, b, yb, y);
  input clk, a, s, b;
  output yb, y;
  wire v, g, m, s1, s2, s3;
  BUF_X1 d1 (.A(s), .Z(s1));
  BUF_X1 d2 (.A(s1), .Z(s2));
  BUF_X1 d3 (.A(s2), .Z(s3));
  NAND2_X1 u1 (.A(a), .B(s3), .Z(v));
  INV_X1 u2 (.A(v), .Z(m));
  DFF_X1 r (.D(m), .CK(clk), .Q(y));
  INV_X1 w1 (.A(b), .Z(g));
  INV_X1 w2 (.A(g), .Z(yb));
endmodule
)";
    struct Beside : Again
    {
        le::RcCornerId corner;
        le::NetParasiticsId neighbour;
        explicit Beside(const std::string &design = "times", const std::string &text = two_times, const std::vector<std::string> &libs = {})
            : Again(design, text, libs), corner(*session.write("corner").create_rc_corner({.name = "typ"}))
        {
            option("crosstalk", "true");
        }
        void constrain(const char *ports = "[get_ports {a s}]")
        {
            neighbour = coupled_wire(*this, corner, "g", "w1/Z", "w2/A", {}, 0);
            coupled_wire(*this, corner, "v", "u1/Z", "u2/A", neighbour, 6);
            sdc({"create_clock -name clk -period 10 [get_ports clk]", "set_input_transition 0.05 [all_inputs]", "set_input_delay 1 -clock clk [get_ports b]",
                 std::format("set_input_delay 1 -clock clk {}", ports).c_str()});
            // The slow way takes a load.
            sdc({"set_load 0.1 [get_nets {s1 s2 s3}]"});
        }
        EdgeId to(const char *pin) const
        {
            const auto &graph = timed->arrivals().graph();
            return graph.in_edges(graph.vertex(graph.netlist().find_pin(pin), false)).front();
        }
        // The worst path from an input over v, for the transition of v; and its point at u2/A.
        TimingPath from(const char *input, int mm, int rf, Recalc recalc = Recalc::listed)
        {
            for (const TimingPath &p : all(recalc))
                if (p.check.mm == mm && at_v(p) && at_v(p)->rf == rf && p.points.front().vertex == timed->arrivals().graph().vertex(netlist->find_pin(input), true))
                    return p;
            ADD_FAILURE() << input;
            return {};
        }
        const PathPoint *at_v(const TimingPath &p) const
        {
            const EdgeId e = to("u2/A");
            const auto found = std::ranges::find(p.points, e, &PathPoint::edge);
            return found == p.points.end() ? nullptr : &*found;
        }
    };

    // Each net's own crosstalk is what the calculator says for the switching the path has there. How many are less than the graph's.
    std::size_t own_noise(Again &f)
    {
        const auto paths = f.all();
        const DelayCalc &d = *f.timed->arrivals().clocks().delays_ptr();
        const Derates &derates = f.timed->arrivals().clocks().derates();
        const le::ext::ReadView view = f.session.read();
        const auto details = *f.engine->crosstalk_details(view, f.scenario);
        std::size_t less = 0;
        for (const TimingPath &p : paths)
            for (std::size_t i = 1; i < p.points.size(); ++i)
            {
                const PathPoint &x = p.points[i], &before = p.points[i - 1];
                const PathSwitching *own = x.own.alone();
                const auto *graph = x.edge == sta::graph::none ? nullptr : d.crosstalk(x.edge);
                if (!graph)
                    EXPECT_FALSE(own);
                if (!own)
                    continue;
                ++less;
                EXPECT_EQ(own->slew, before.slew);
                EXPECT_EQ(own->clock, Arrivals::tag(p.check.launch).clock);
                EXPECT_NEAR((own->first + own->last) / 2, before.arrival, 1e-20);
                EXPECT_EQ(own->first == own->last, before.spread.variance == 0);
                const auto alone = details(x.edge, p.check.mm, x.rf, own);
                if (!alone)
                {
                    ADD_FAILURE();
                    continue;
                }
                const double in_graph = graph->delay[p.check.mm][x.rf], noise = p.check.mm == late ? std::min(alone->delta.delay, in_graph) : std::max(alone->delta.delay, in_graph);
                const double quiet = d.net_case(x.edge, p.check.mm, x.rf, own->slew, nullptr).delay, all = d.edge(x.edge).delay[p.check.mm][x.rf][x.rf];
                if (!d.options().currents)
                {
                    EXPECT_NEAR(x.own.delay, p.check.mm == late ? std::min(quiet + noise, all) : std::max(quiet + noise, all), 1e-18);
                    if (x.own.delay != all)
                        EXPECT_NEAR(x.crosstalk, derates.crosstalk(noise, x.edge, p.check.mm, x.rf, PathUse::data), 1e-20);
                }
            }
        return less;
    }
}

// A neighbour that switches with the fast way only: the graph takes it for both.
TEST(PathRecalc, CrosstalkAtItsOwnTime)
{
    Beside f;
    f.constrain();
    for (const int rf : {rise, fall})
    {
        const TimingPath fast = f.from("a", late, rf), slow = f.from("s", late, rf), before = f.from("s", late, rf, Recalc::off);
        const double graph = f.timed->arrivals().clocks().delays_ptr()->crosstalk(f.to("u2/A"))->delay[late][rf];
        ASSERT_GT(graph, 1e-12);
        EXPECT_GT(f.at_v(fast)->crosstalk, 0.5 * graph);
        EXPECT_EQ(f.at_v(before)->crosstalk, graph);
        EXPECT_EQ(f.at_v(slow)->crosstalk, 0);
        ASSERT_TRUE(f.at_v(slow)->own.alone());
        EXPECT_GE(slow.slack(), before.slack() + graph - 1e-18);
        // And the other way round for early data.
        const double sooner = f.timed->arrivals().clocks().delays_ptr()->crosstalk(f.to("u2/A"))->delay[early][rf];
        ASSERT_LT(sooner, -1e-12);
        EXPECT_EQ(f.at_v(f.from("s", early, rf))->crosstalk, 0);
        EXPECT_LT(f.at_v(f.from("a", early, rf))->crosstalk, 0.5 * sooner);
    }
    EXPECT_GT(own_noise(f), 0u);
    // Any time is any time.
    f.option("crosstalk_any_time", "true");
    EXPECT_NEAR(f.at_v(f.from("s", late, rise))->crosstalk, f.at_v(f.from("s", late, rise, Recalc::off))->crosstalk, 1e-15);
    f.option("crosstalk", "false");
    EXPECT_EQ(f.at_v(f.from("s", late, rise))->crosstalk, 0);
    EXPECT_FALSE(f.at_v(f.from("s", late, rise))->own.alone());
}

// What the own crosstalk comes from changes alone; it is worked out anew by every search.
TEST(PathRecalc, OwnCrosstalkFollowsEachDependency)
{
    Beside f("times", two_times, {sized_library("strong", "X4", 0.6)});
    // A small neighbour counts for a third of its coupling.
    f.option("crosstalk_small_chance", "0.01");
    f.constrain();
    const auto see = [&]
    {
        std::vector<double> out;
        for (const int mm : {early, late})
            for (const char *input : {"a", "s"})
            {
                const TimingPath p = f.from(input, mm, rise);
                out.insert(out.end(), {f.at_v(p)->crosstalk, p.slack()});
            }
        return out;
    };
    const auto first = see();
    const auto follows = [&](const char *what, const auto &change)
    {
        SCOPED_TRACE(what);
        change();
        const auto now = see();
        bool other = false;
        for (std::size_t i = 0; i < now.size(); i += 2)
            other |= now[i] != first[i];
        EXPECT_TRUE(other);
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_EQ(see(), first);
        ASSERT_TRUE(*f.session.write().redo());
        EXPECT_EQ(see(), now);
        ASSERT_TRUE(*f.session.write().undo());
        EXPECT_EQ(see(), first);
    };
    follows("when the neighbour switches", [&] { f.sdc({"set_input_delay 1.05 -clock clk [get_ports b]"}); });
    follows("when the path does", [&] { f.sdc({"set_input_delay 1.05 -clock clk [get_ports a]"}); });
    follows("the path's transition", [&] { f.sdc({"set_input_transition 0.3 [get_ports a]"}); });
    follows("the neighbour's transition", [&] { f.swap("w1", "INV_X4"); });
    follows("the coupling", [&] { coupled_wire(f, f.corner, "v", "u1/Z", "u2/A", f.neighbour, 9); });
    follows("the coupling's scale", [&] { ASSERT_TRUE(f.session.write("edit").update_rc_corner(f.corner, {.coupling_scale = 1.5})); });
    follows("the limits", [&] { f.option("crosstalk_min_share", "0.9"); });
    follows("any time", [&] { f.option("crosstalk_any_time", "true"); });
    follows("a net to ignore",
            [&]
            {
                const auto net = [&](const char *name) { return std::vector{f.netlist->net_occurrence(f.netlist->find_net(name))}; };
                ASSERT_TRUE(f.session.write("edit").create_sta_crosstalk_ignore({.scenario = f.scenario, .nets = net("v"), .neighbours = net("g")}));
            });
}

// For late data the path's latest start is enough, for early data its earliest: against the same neighbours no
// start on the other side of it ends beyond.
TEST(PathRecalc, NoOtherStartIsWorse)
{
    Beside f;
    f.constrain();
    f.slacks();
    const le::ext::ReadView view = f.session.read();
    const auto details = *f.engine->crosstalk_details(view, f.scenario);
    const EdgeId e = f.to("u2/A");
    std::size_t disturbed = 0;
    for (const int mm : {early, late})
        for (const int rf : {rise, fall})
            for (int i = 0; i < 40; ++i)
            {
                // From well before the neighbour to well after it.
                const double start = (0.9 + 0.01 * i) * ns;
                const auto end = [&](double t)
                {
                    const PathSwitching own{.clock = 0, .clock_edge = 0, .first = t, .last = t, .slew = 0.05 * ns};
                    const auto d = details(e, mm, rf, &own);
                    disturbed += d->delta.delay != 0;
                    return t + d->delta.delay;
                };
                const double at = end(start);
                for (const double away : {0.002, 0.005, 0.01, 0.02, 0.05, 0.1})
                    if (mm == late)
                        EXPECT_LE(end(start - away * ns), at + 0.0002 * ns) << i << " " << away;
                    else
                        EXPECT_GE(end(start + away * ns), at - 0.0002 * ns) << i << " " << away;
            }
    EXPECT_GT(disturbed, 100u);
}

// One calculator for path after path gives what the net alone does, whatever it was asked before.
TEST(PathRecalc, OwnCrosstalkOfOnePathAfterAnother)
{
    Beside f;
    f.constrain();
    f.slacks();
    const le::ext::ReadView view = f.session.read();
    const auto details = *f.engine->crosstalk_details(view, f.scenario);
    const PathCrosstalk one = *f.engine->path_crosstalk(view, f.scenario);
    const PathSwitching base{.clock = 0, .clock_edge = 0, .first = 1.05 * ns, .last = 1.05 * ns, .slew = 0.05 * ns};
    std::vector<PathSwitching> asked(6, base);
    asked[1].first = 0.9 * ns;
    asked[2].last = 1.2 * ns;
    asked[3].slew = 0.4 * ns;
    asked[4].clock_edge = 1;
    asked[5].first = asked[5].last = 5 * ns;
    std::set<std::pair<double, double>> different;
    for (int round = 0; round < 2; ++round)
        for (const char *pin : {"u2/A", "w2/A"})
            for (const int mm : {early, late})
                for (const int rf : {rise, fall})
                    for (const PathSwitching &own : asked)
                    {
                        const auto alone = details(f.to(pin), mm, rf, &own);
                        const auto found = one(f.to(pin), mm, rf, own);
                        ASSERT_TRUE(alone && found);
                        EXPECT_EQ(found->delay, alone->delta.delay);
                        EXPECT_EQ(found->slew, alone->delta.slew);
                        if (pin[0] == 'u' && mm == late && rf == rise)
                            different.insert({found->delay, found->slew});
                    }
    EXPECT_GE(different.size(), 4u);
}

// Many paths over coupled nets: never worse than in the graph, and the worst found is the worst of all.
TEST(PathRecalc, CrosstalkOnRandomDesigns)
{
    std::size_t better = 0, less = 0;
    for (unsigned seed = 1; seed <= 16; ++seed)
    {
        SCOPED_TRACE(seed);
        std::mt19937 random(seed);
        const auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        std::string body, wires;
        std::vector<std::string> nets{"a", "b", "c"};
        // One load each, so that a net's extraction is two pins.
        std::vector<std::array<std::string, 3>> links;
        std::vector<std::string> free{"a", "b", "c", "a", "b", "c", "a", "b", "c", "a", "b", "c"};
        std::map<std::string, std::string> driver;
        for (int i = 0; i < 10; ++i)
        {
            const auto take = [&](const std::string &pin)
            {
                const std::size_t at = pick(free.size());
                const std::string net = free[at];
                free.erase(free.begin() + static_cast<std::ptrdiff_t>(at));
                if (driver.contains(net))
                    links.push_back({net, driver[net], pin});
                return net;
            };
            const bool two = pick(3) != 0;
            const std::string g = std::format("g{}", i), a = take(g + "/A");
            const std::string b = two ? take(g + "/B") : "";
            body += two ? std::format("  {} {} (.A({}), .B({}), .Z(n{}));\n", pick(2) ? "NAND2_X1" : "XOR2_X1", g, a, b, i) : std::format("  INV_X1 {} (.A({}), .Z(n{}));\n", g, a, i);
            wires += std::format("  wire n{0}, h{0};\n", i);
            // The other load of a net comes after a buffer.
            body += std::format("  BUF_X1 k{0} (.A(n{0}), .Z(h{0}));\n", i);
            links.push_back({std::format("n{}", i), g + "/Z", std::format("k{}/A", i)});
            driver[std::format("h{}", i)] = std::format("k{}/Z", i);
            free.push_back(std::format("h{}", i));
        }
        std::string outs, ports;
        for (std::size_t i = 0; i < free.size(); ++i)
            if (driver.contains(free[i]))
            {
                body += std::format("  DFF_X1 r{0} (.D({1}), .CK(clk), .Q(q{0}));\n", i, free[i]);
                links.push_back({free[i], driver[free[i]], std::format("r{}/D", i)});
                ports += std::format(", q{}", i);
                outs += std::format("  output q{};\n", i);
            }
        const std::string name = std::format("beside{}", seed);
        const bool statistical = seed % 4 == 1, currents = seed % 4 == 2;
        Beside f(name, "module " + name + " (clk, a, b, c" + ports + ");\n  input clk, a, b, c;\n" + outs + wires + body + "endmodule\n",
                 currents ? std::vector{with_currents(standard_library())} : std::vector<std::string>{});
        f.sdc({"create_clock -name clk -period 0.6 [get_ports clk]", "set_input_transition 0.05 [all_inputs]", "set_input_transition 0.3 [get_ports b]", "set_input_delay 0.1 -clock clk [get_ports a]",
               "set_input_delay 0.12 -clock clk [get_ports b]", "set_input_delay 0.2 -clock clk [get_ports c]"});
        if (currents)
            f.option("delay_calc_model", "ccs");
        if (statistical)
        {
            f.vary_all();
        }
        if (seed % 4 == 3)
            f.sdc({"set_timing_derate -late 1.1", "set_timing_derate -early 0.9", "set_timing_derate -late -dynamic 1.4"});
        le::NetParasiticsId last{};
        for (const auto &[net, from, to] : links)
            last = coupled_wire(f, f.corner, net, from, to, last, last.valid() ? 5 : 0);
        better += none_worse(f);
        less += own_noise(f);
        compare_worst(f, "worst");
    }
    EXPECT_GT(better, 100u);
    EXPECT_GT(less, 100u);
}

// Crosstalk comes on top of a delay that is given, and data no clock launches has no time of its own.
TEST(PathRecalc, CrosstalkOfGivenDelaysAndUnclockedData)
{
    Beside f;
    f.constrain();
    {
        le::ext::WriteView view = f.session.write("override");
        const auto pin = [&](const char *name) { return f.netlist->pin_occurrence(f.netlist->find_pin(name)); };
        ASSERT_TRUE(view.create_sta_delay_override({.scenario = f.scenario, .kind = le::StaArcKind::NET, .from = pin("u1/Z"), .to = pin("u2/A"), .value = 0.2 * ns}));
    }
    EXPECT_GT(f.at_v(f.from("s", late, rise, Recalc::off))->incr, 0.21 * ns);
    const TimingPath p = f.from("s", late, rise);
    EXPECT_TRUE(f.at_v(p)->own.alone());
    EXPECT_NEAR(f.at_v(p)->incr, 0.2 * ns, 1e-20);
    const TimingPath fast = f.from("a", late, rise);
    EXPECT_GT(f.at_v(fast)->crosstalk, 0);
    EXPECT_NEAR(f.at_v(fast)->incr, 0.2 * ns + f.at_v(fast)->crosstalk, 1e-20);
    Beside g;
    g.constrain("[get_ports a]");
    g.sdc({"set_max_delay 3 -from [get_ports s]"});
    const TimingPath free = g.from("s", late, rise);
    EXPECT_FALSE(g.at_v(free)->own.alone());
    EXPECT_GT(g.at_v(free)->crosstalk, 0);
}

// What a stored delay came from has the path's own crosstalk too.
TEST(PathRecalc, StoredOwnCrosstalk)
{
    Beside f;
    f.constrain();
    const auto snapshot = f.run({"-check", "both", "-count", "50", "-per_endpoint", "50", "-delay_calculation", "-path_recalc", "listed"});
    const le::ext::ReadView view = f.session.read();
    const le::Root &root = view.root();
    std::set<double> noise;
    for (const le::StaPathId id : root.get_sta_snapshot_paths(snapshot))
        for (const le::StaPathStepId step : root.get_sta_path_steps(id))
            if (const le::StaDelayCalculationData *c = root.get_sta_delay_calculation(root.get_sta_path_step_delay_calculation(step)); c && root.get_sta_path_step(step)->name == "u2/A")
            {
                EXPECT_NEAR(c->delay, root.get_sta_path_step(step)->delay, 1e-18);
                EXPECT_NEAR(c->crosstalk_delay, root.get_sta_path_step(step)->crosstalk, 1e-18);
                noise.insert(c->crosstalk_delay);
            }
    EXPECT_GT(noise.size(), 4u);
    EXPECT_TRUE(noise.contains(0.0));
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
