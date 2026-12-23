// The worst paths (STA-067, plan §5.8.10): against a listing of every path
// of small designs, found by walking back from each check on its own; the
// filters, limits per group and per endpoint, unique pins, the points and
// clock ways of a path, giving up, and the same order every time.

#include "search_fixture.hpp"

#include "model/analysis.hpp"
#include "search/paths.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace
{
    using namespace sta::test;
    using sta::graph::EdgeId;
    using sta::graph::VertexId;

    bool is_set(double v) { return v == v; }

    struct Point
    {
        VertexId v;
        int rf;
        EdgeId edge;
        auto operator<=>(const Point &) const = default;
    };
    // One whole path: its check, where it starts and its points in order.
    struct Whole
    {
        Check check;
        std::vector<Point> points;
        double arrival = 0;
        // A clock that branches off its network as data: its source.
        Point source{sta::graph::none, 0, sta::graph::none};

        double slack() const { return check.mm == late ? check.required - arrival : arrival - check.required; }
        auto key() const { return std::tuple(check.mm, check.group, check.launch, check.clock, check.clock_edge, check.kind, points); }
    };

    struct Paths : Clocks
    {
        using Clocks::Clocks;
        std::shared_ptr<const Slacks> timed;

        const Slacks &slacks()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->slacks(view, scenario);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            timed = result ? *result : nullptr;
            return *timed;
        }

        // Every path to an arrival, walked back over the graph.
        std::vector<Whole> to(VertexId v, TagId tag, int mm, int rf) const
        {
            const Arrivals &arrivals = timed->arrivals();
            const auto &clocks = arrivals.clocks();
            const auto &network = clocks.network();
            const auto &graph = arrivals.graph();
            const Tag t = Arrivals::tag(tag);
            const Arrival *here = arrivals.find(v, tag);
            if (!here || !is_set(here->v[mm][rf]))
                return {};
            std::vector<Whole> out;
            if (graph.in_edges(v).empty())
            {
                Whole w;
                w.points = {{v, rf, sta::graph::none}};
                w.arrival = here->v[mm][rf];
                return {w};
            }
            const Cases *ideal = arrivals.ideal_latency(v);
            for (EdgeId e : graph.in_edges(v))
            {
                const VertexId from = graph.edges()[e].from;
                for (int i : {rise, fall})
                {
                    const double delay = clocks.delays_ptr()->edge(e).delay[mm][i][rf] + (ideal ? (*ideal)[mm][rf] : 0.0);
                    if (!is_set(delay))
                        continue;
                    const int point = t.clock < 0 ? -1 : network.point(t.clock, from);
                    auto start = [&](double at)
                    {
                        if (!is_set(at))
                            return;
                        Whole w;
                        w.points = {{from, i, sta::graph::none}, {v, rf, e}};
                        w.arrival = at + delay;
                        if (t.clock_as_data)
                            w.source.v = network.clocks()[static_cast<std::size_t>(t.clock)].sources.front();
                        out.push_back(w);
                    };
                    if (network.edge_kind(e) == ClockEdge::sequential)
                    {
                        if (point >= 0 && !t.clock_as_data)
                            start(clocks.arrival(t.clock, point, mm, t.edge, i));
                        continue;
                    }
                    if (network.edge_kind(e) != ClockEdge::combinational && network.edge_kind(e) != ClockEdge::preset_clear)
                        continue;
                    for (Whole w : to(from, tag, mm, i))
                    {
                        w.points.push_back({v, rf, e});
                        w.arrival += delay;
                        out.push_back(w);
                    }
                    if (t.clock_as_data && point >= 0 && network.points(t.clock)[static_cast<std::size_t>(point)].clock_path)
                        start(clocks.raw(t.clock, point, mm, t.edge, i));
                }
            }
            return out;
        }

        std::vector<Whole> all() const
        {
            std::vector<Whole> out;
            for (VertexId v = 0; v < timed->arrivals().graph().vertices().size(); ++v)
                timed->for_each_check(v,
                                      [&](const Check &c)
                                      {
                                          for (Whole w : to(v, c.launch, c.mm, c.rf))
                                          {
                                              w.check = c;
                                              out.push_back(std::move(w));
                                          }
                                      });
            return out;
        }

        sta::sdc::CompiledTargets pins(std::initializer_list<const char *> names) const
        {
            sta::sdc::CompiledTargets out;
            for (const char *name : names)
            {
                out.pins.push_back(netlist->find_pin(name));
                EXPECT_NE(out.pins.back(), sta::netlist::none) << name;
            }
            return out;
        }
        PointSet set(const sta::sdc::CompiledTargets &targets, le::StaRiseFall rf = le::StaRiseFall::BOTH) const
        {
            return PointSet::of(timed->arrivals().clocks().network(), targets, rf);
        }
        PointSet set(std::initializer_list<const char *> names, le::StaRiseFall rf = le::StaRiseFall::BOTH) const { return set(pins(names), rf); }
        std::string name(VertexId v) const { return netlist->pin_name(timed->arrivals().graph().vertices()[v].pin); }
    };

    bool matches(const Whole &w, const PathQuery &q)
    {
        const Tag launch = Arrivals::tag(w.check.launch);
        const Point &start = w.points.front();
        if (q.from && !q.from->has(start.v, start.rf) && !q.from->has_clock(launch.clock, launch.edge) &&
            !(w.source.v != sta::graph::none && (q.from->has(w.source.v, launch.edge))))
            return false;
        if (q.to && !q.to->has(w.points.back().v, w.points.back().rf) && !q.to->has_clock(w.check.clock, w.check.clock_edge))
            return false;
        // Some way of picking a point for each set, in order.
        std::size_t at = 0;
        for (const PointSet &t : q.through)
        {
            while (at < w.points.size() && !t.has(w.points[at].v, w.points[at].rf))
                ++at;
            if (at == w.points.size())
                return false;
        }
        return (w.check.mm == late ? q.setup : q.hold) && (q.groups.empty() || std::ranges::find(q.groups, w.check.group) != q.groups.end()) &&
               !(q.slack_lesser_than && w.slack() >= *q.slack_lesser_than) && !(q.slack_greater_than && w.slack() <= *q.slack_greater_than);
    }

    // find_paths() against the listing; the number of paths.
    std::size_t compare(const Paths &f, const std::vector<Whole> &all, const PathQuery &q, const std::string &what)
    {
        SCOPED_TRACE(what);
        std::map<std::pair<int, int>, std::vector<const Whole *>> groups;
        for (const Whole &w : all)
            if (matches(w, q))
                groups[{w.check.mm == late ? 0 : 1, w.check.group}].push_back(&w);
        std::vector<double> expected;
        std::vector<std::pair<int, int>> order;
        for (auto &[key, list] : groups)
        {
            std::ranges::stable_sort(list, {}, &Whole::slack);
            std::map<VertexId, std::size_t> per;
            std::set<std::vector<VertexId>> seen;
            std::size_t n = 0;
            for (const Whole *w : list)
            {
                std::vector<VertexId> vs;
                for (const Point &p : w->points)
                    vs.push_back(p.v);
                if (n == q.max_paths || per[w->check.endpoint] == q.nworst || (q.unique_pins && !seen.insert(vs).second))
                    continue;
                ++n;
                ++per[w->check.endpoint];
                expected.push_back(w->slack());
                order.push_back(key);
            }
        }
        sta::util::MessageLog log;
        const std::vector<TimingPath> found = find_paths(*f.timed, q, nullptr, &log);
        EXPECT_TRUE(log.counts().empty());
        EXPECT_EQ(found.size(), expected.size());
        std::map<decltype(all.front().key()), double> known;
        for (const Whole &w : all)
            if (matches(w, q))
                known[w.key()] = w.slack();
        for (std::size_t i = 0; i < std::min(found.size(), expected.size()); ++i)
        {
            const TimingPath &p = found[i];
            EXPECT_NEAR(p.slack(), expected[i], 1e-20) << i;
            EXPECT_EQ(std::pair(p.check.mm == late ? 0 : 1, p.check.group), order[i]) << i;
            Whole w;
            w.check = p.check;
            for (const PathPoint &x : p.points)
                w.points.push_back({x.vertex, x.rf, x.edge});
            const auto it = known.find(w.key());
            if (it == known.end())
            {
                ADD_FAILURE() << "path " << i << " isn't one, doesn't match or came twice";
                continue;
            }
            EXPECT_NEAR(it->second, p.slack(), 1e-20) << i;
            known.erase(it);
        }
        return found.size();
    }

    // Reconverging logic between three registers, two clocks on one port, a
    // third on another, a clock as a mux's select, inputs and outputs.
    const char *const web = R"(
module web (ck, cb, a, b, y, z);
  input ck, cb, a, b;
  output y, z;
  wire k1, k2, q1, q2, q3, n1, n2, n3, n4, x2;
  CKBUF_X1 c1 (.A(ck), .Z(k1));
  CKBUF_X1 c2 (.A(k1), .Z(k2));
  DFF_X1 r1 (.D(a), .CK(k1), .Q(q1));
  DFF_X1 r2 (.D(x2), .CK(k2), .Q(q2));
  XOR2_X1 x1 (.A(q1), .B(q2), .Z(n1));
  NAND2_X1 g1 (.A(n1), .B(b), .Z(n2));
  AOI21_X1 g2 (.A1(n1), .A2(n2), .B(q1), .Z(n3));
  MUX2_X1 m1 (.I0(n3), .I1(n2), .S(k1), .Z(n4));
  DFF_X1 r3 (.D(n4), .CK(cb), .Q(q3));
  XOR2_X1 x3 (.A(q3), .B(n1), .Z(x2));
  BUF_X1 o1 (.A(n3), .Z(y));
  INV_X1 o2 (.A(q3), .Z(z));
endmodule
)";
    void constrain(Paths &f)
    {
        f.sdc({"create_clock -name clk -period 1 [get_ports ck]", "create_clock -name slow -period 1.5 -waveform {0.2 0.9} -add [get_ports ck]",
               "create_clock -name other -period 0.75 [get_ports cb]", "set_propagated_clock clk", "set_clock_latency 0.1 other",
               "set_clock_latency -source -early 0.02 clk", "set_clock_latency -source -late 0.05 clk", "set_input_delay 0.1 -clock clk [get_ports a]",
               "set_input_delay -rise 0.23 -clock slow -clock_fall [get_ports b]", "set_output_delay 0.2 -clock other [get_ports y]",
               "set_output_delay -max 0.15 -clock clk [get_ports z]", "set_clock_uncertainty 0.01 [all_clocks]"});
    }
    constexpr std::size_t every = 1000000;
}

TEST(Paths, EveryPathOnce)
{
    Paths f("web", web);
    constrain(f);
    f.slacks();
    const auto all = f.all();
    const std::size_t n = compare(f, all, {.max_paths = every, .nworst = every}, "all");
    EXPECT_EQ(n, all.size());
    EXPECT_GT(n, 300u);
    std::set<Fanin::Kind> starts;
    for (const TimingPath &p : find_paths(*f.timed, {.max_paths = every, .nworst = every}))
        starts.insert(p.start);
    EXPECT_EQ(starts, (std::set{Fanin::Kind::start, Fanin::Kind::launch, Fanin::Kind::clock}));
}

TEST(Paths, WorstPerEndpointAndGroup)
{
    Paths f("web", web);
    constrain(f);
    const Slacks &s = f.slacks();
    const auto all = f.all();
    for (std::size_t max_paths : {1, 2, 7, 50, 400})
        for (std::size_t nworst : {1, 2, 5, 60})
            for (bool unique : {false, true})
                compare(f, all, {.max_paths = max_paths, .nworst = nworst, .unique_pins = unique}, std::format("{} {} {}", max_paths, nworst, unique));
    compare(f, all, {.max_paths = every, .nworst = every, .unique_pins = true}, "every unique");
    for (int group = 0; group < s.group_count(); ++group)
        compare(f, all, {.groups = {group}, .max_paths = 20, .nworst = 6}, s.group_name(group));
    EXPECT_EQ(compare(f, all, {.max_paths = 0}, "none"), 0u);
    EXPECT_EQ(compare(f, all, {.nworst = 0}, "none"), 0u);
    for (const TimingPath &p : find_paths(s, {.setup = false}))
        EXPECT_EQ(p.check.mm, early);
    compare(f, all, {.setup = false, .max_paths = 30, .nworst = 30}, "hold");
    compare(f, all, {.hold = false, .max_paths = 30, .nworst = 30}, "setup");
    // One path per endpoint is each endpoint's worst slack.
    const auto worst = find_paths(s, {.max_paths = every});
    ASSERT_EQ(worst.size(), s.endpoints().size());
    for (const EndpointSlack &e : s.endpoints())
    {
        const auto it = std::ranges::find_if(worst, [&](const TimingPath &p) { return p.check.endpoint == e.endpoint && p.check.mm == e.mm && p.check.group == e.group; });
        ASSERT_NE(it, worst.end());
        EXPECT_NEAR(it->slack(), e.slack, 1e-20);
    }
}

TEST(Paths, Filters)
{
    Paths f("web", web);
    constrain(f);
    f.slacks();
    const auto all = f.all();
    auto both = [&](PathQuery q, const std::string &what)
    {
        q.max_paths = q.nworst = every;
        const std::size_t n = compare(f, all, q, what);
        EXPECT_LT(n, all.size()) << what;
        // The first few, which the bounds have to be right for.
        q.max_paths = 9;
        q.nworst = 4;
        compare(f, all, q, what + " (worst)");
        q.unique_pins = true;
        compare(f, all, q, what + " (unique)");
        return n;
    };
    using enum le::StaRiseFall;
    sta::sdc::CompiledTargets cell, net, clk, slow, other;
    cell.instances = {f.netlist->find_instance("x1")};
    net.nets = {f.netlist->find_net("n2")};
    clk.clocks = {"clk"};
    slow.clocks = {"slow"};
    other.clocks = {"other"};

    EXPECT_GT(both({.from = f.set({"r1/CK"})}, "from a clock pin"), 0u);
    EXPECT_GT(both({.from = f.set({"a", "b"})}, "from inputs"), 0u);
    EXPECT_GT(both({.from = f.set({"a"}, FALL)}, "from a falling input"), 0u);
    EXPECT_EQ(both({.from = f.set({"b"}, FALL)}, "from an input that only rises"), 0u);
    EXPECT_GT(both({.from = f.set({"ck"})}, "from a clock's port"), 0u);
    EXPECT_GT(both({.from = f.set({"ck"}, FALL)}, "from a clock's port, falling"), 0u);
    EXPECT_GT(both({.from = f.set(slow)}, "from a clock"), 0u);
    EXPECT_GT(both({.from = f.set(slow, FALL)}, "from a clock's falling edge"), 0u);
    EXPECT_EQ(both({.from = f.set({"x1/Z"})}, "from no startpoint"), 0u);
    EXPECT_GT(both({.to = f.set({"r3/D"})}, "to a pin"), 0u);
    EXPECT_GT(both({.to = f.set({"y"}, RISE)}, "to a rising port"), 0u);
    EXPECT_GT(both({.to = f.set(other)}, "to a clock"), 0u);
    EXPECT_EQ(both({.to = f.set(other, FALL)}, "to an edge that captures nothing"), 0u);
    EXPECT_GT(both({.through = {f.set({"x1/Z"})}}, "through a pin"), 0u);
    EXPECT_GT(both({.through = {f.set({"x1/A"}, FALL)}}, "through a falling pin"), 0u);
    EXPECT_GT(both({.through = {f.set(cell)}}, "through a cell"), 0u);
    EXPECT_GT(both({.through = {f.set(net)}}, "through a net"), 0u);
    EXPECT_GT(both({.through = {f.set({"x1/Z"}), f.set({"g1/Z", "x3/Z"})}}, "through two"), 0u);
    EXPECT_GT(both({.through = {f.set(cell), f.set(net), f.set({"g2/A2", "m1/I1"})}}, "through three"), 0u);
    EXPECT_GT(both({.through = {f.set({"x1/Z"}), f.set({"x1/Z", "g1/Z"})}}, "one pin for two"), 0u);
    EXPECT_EQ(both({.through = {f.set({"g1/Z"}), f.set({"x1/Z"})}}, "in the wrong order"), 0u);
    EXPECT_EQ(both({.through = {PointSet{}}}, "through nothing"), 0u);
    EXPECT_GT(both({.from = f.set({"r2/CK"}), .through = {f.set({"g1/A"})}, .to = f.set({"r3/D"}, RISE)}, "all three"), 0u);
    EXPECT_GT(both({.from = f.set(clk), .through = {f.set({"x1/B"}, RISE), f.set({"g2/Z"}, FALL)}, .to = f.set(other)}, "between clocks"), 0u);

    // Slack ranges, both ends left out, from the listing's own middle.
    std::vector<double> slacks;
    for (const Whole &w : all)
        slacks.push_back(w.slack());
    std::ranges::sort(slacks);
    const double low = (slacks[slacks.size() / 3] + slacks[slacks.size() / 3 + 1]) / 2 + 1e-16, high = slacks[slacks.size() * 2 / 3] + 1e-16;
    EXPECT_GT(both({.slack_lesser_than = low}, "below"), 0u);
    EXPECT_GT(both({.slack_greater_than = high}, "above"), 0u);
    EXPECT_GT(both({.slack_lesser_than = high, .slack_greater_than = low}, "between"), 0u);
    const double exactly = find_paths(*f.timed, {.hold = false}).front().slack();
    for (const TimingPath &p : find_paths(*f.timed, {.hold = false, .max_paths = every, .nworst = 5, .slack_greater_than = exactly}))
        EXPECT_GT(p.slack(), exactly);
}

TEST(Paths, OtherDesigns)
{
    for (const char *design : {"reg2reg", "multiclock", "gated"})
    {
        Paths f(design);
        if (design == std::string("reg2reg"))
            f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.2 -clock clk [concat [get_ports a] [get_ports b] [get_ports rst_n]]",
                   "set_output_delay 0.1 -clock clk [get_ports out]", "set_propagated_clock clk"});
        else if (design == std::string("gated"))
            f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.2 -clock clk [concat [get_ports en] [get_ports en2] [get_ports d]]",
                   "set_output_delay 0.1 -clock clk [all_outputs]"});
        else
            f.sdc({"create_clock -name a -period 1 [get_ports clk_a]", "create_clock -name b -period 0.8 [get_ports clk_b]",
                   "create_generated_clock -name half -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]", "set_input_delay 0.2 -clock a [get_ports d]",
                   "set_output_delay 0.1 -clock b [get_ports out]"});
        const Slacks &s = f.slacks();
        const auto all = f.all();
        EXPECT_EQ(compare(f, all, {.max_paths = every, .nworst = every}, design), all.size());
        EXPECT_FALSE(all.empty());
        compare(f, all, {.max_paths = 5, .nworst = 2}, design);
        if (design != std::string("multiclock"))
        {
            EXPECT_GT(find_paths(s, {.groups = {design[0] == 'r' ? s.async_group() : s.clock_gating_group()}}).size(), 0u);
        }
    }
}

// timing_enable_preset_clear_arcs: resets from an input, another register and
// a clock go on to the output, and paths through them are listed.
TEST(Paths, ThroughResets)
{
    Paths f("resets", R"(
module resets (clk, rst, d, q);
  input clk, rst, d;
  output q;
  wire a, b, k, c;
  BUF_X1 u (.A(clk), .Z(k));
  DFFR_X1 r1 (.D(d), .CK(clk), .RN(rst), .Q(a));
  DFFR_X1 r2 (.D(a), .CK(clk), .RN(a), .Q(b));
  DFFR_X1 r3 (.D(b), .CK(clk), .RN(k), .Q(c));
  DFF_X1 r4 (.D(c), .CK(clk), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.2 -clock clk [concat [get_ports d] [get_ports rst]]",
           "set_output_delay 0.1 -clock clk [get_ports q]"});
    f.slacks();
    const std::size_t before = f.all().size();
    auto through = [&](const char *pin) { return find_paths(*f.timed, {.through = {f.set({pin}), f.set({"r4/D"})}, .hold = false, .max_paths = every, .nworst = every}); };
    EXPECT_TRUE(through("r3/RN").empty());
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "timing_enable_preset_clear_arcs", "true"));
    }
    f.slacks();
    const auto all = f.all();
    EXPECT_GT(all.size(), before);
    EXPECT_EQ(compare(f, all, {.max_paths = every, .nworst = every}, "resets"), all.size());
    compare(f, all, {.through = {f.set({"r2/RN"})}, .max_paths = 5, .nworst = 2}, "through a reset");
    const auto clocked = through("r3/RN");
    ASSERT_FALSE(clocked.empty());
    EXPECT_TRUE(Arrivals::tag(clocked.front().check.launch).clock_as_data);
    const auto from_input = find_paths(*f.timed, {.from = f.set({"rst"}), .to = f.set({"r2/D"}), .hold = false});
    ASSERT_EQ(from_input.size(), 1u);
    EXPECT_EQ(from_input.front().points.size(), 4u); // rst, r1/RN, r1/Q, r2/D
}

// What a path says of itself adds up, along the data and along the clocks.
TEST(Paths, PointsAndClocks)
{
    Paths f("web", web);
    constrain(f);
    const Slacks &s = f.slacks();
    const Arrivals &arrivals = s.arrivals();
    const auto &graph = arrivals.graph();
    const auto &delays = *arrivals.clocks().delays_ptr();
    auto sums = [&](const std::vector<PathPoint> &points)
    {
        double sum = 0;
        for (std::size_t i = 0; i < points.size(); ++i)
        {
            sum += points[i].incr;
            EXPECT_NEAR(points[i].arrival, sum, 1e-20);
            if (i == 0)
            {
                EXPECT_EQ(points[i].edge, sta::graph::none);
            }
            else
            {
                EXPECT_EQ(graph.edges()[points[i].edge].from, points[i - 1].vertex);
                EXPECT_EQ(graph.edges()[points[i].edge].to, points[i].vertex);
            }
        }
        return sum;
    };
    for (const TimingPath &p : find_paths(s, {.max_paths = 200, .nworst = 50}))
    {
        EXPECT_NEAR(sums(p.points), p.check.arrival, 1e-20);
        EXPECT_EQ(p.points.back().vertex, p.check.endpoint);
        EXPECT_EQ(p.points.back().rf, p.check.rf);
        for (const PathPoint &x : p.points)
        {
            EXPECT_EQ(x.slew, delays.slew(x.vertex, p.check.mm, x.rf));
            const auto &v = graph.vertices()[x.vertex];
            EXPECT_EQ(x.capacitance, v.drives ? delays.load(x.vertex, p.check.mm, x.rf) : 0.0);
            EXPECT_EQ(x.fanout, v.drives ? delays.fanout(graph.netlist().pins()[v.pin].net) : 0u);
        }
        if (p.start == Fanin::Kind::start)
        {
            EXPECT_TRUE(p.launch_clock.empty());
        }
        else
        {
            ASSERT_FALSE(p.launch_clock.empty());
            EXPECT_EQ(f.name(p.launch_clock.front().vertex), Arrivals::tag(p.check.launch).clock == 2 ? "cb" : "ck");
            EXPECT_EQ(p.launch_clock.back().vertex, p.points.front().vertex);
            EXPECT_EQ(p.launch_clock.back().rf, p.points.front().rf);
            EXPECT_NEAR(sums(p.launch_clock), p.points.front().arrival, 1e-20);
        }
        EXPECT_EQ(p.capture_clock.empty(), p.check.kind == CheckKind::output);
        if (!p.capture_clock.empty())
        {
            EXPECT_EQ(p.capture_clock.back().vertex, p.check.clock_vertex);
            EXPECT_NEAR(sums(p.capture_clock), p.check.clock_arrival, 1e-20);
        }
    }
    // r2's own clock: port, two buffers, pin, with the late latency and delays.
    const auto worst = find_paths(s, {.from = f.set({"r2/CK"}), .hold = false});
    ASSERT_FALSE(worst.empty());
    const auto from_clk = std::ranges::find_if(worst, [](const TimingPath &p) { return Arrivals::tag(p.check.launch).clock == 0; });
    ASSERT_NE(from_clk, worst.end());
    ASSERT_EQ(from_clk->launch_clock.size(), 6u);
    expect_near(from_clk->launch_clock.front().arrival, 0.05 * ns);
    EXPECT_GT(from_clk->launch_clock[2].incr, 0);
}

TEST(Paths, ClockAsDataFromItsSource)
{
    Paths f("asdata", R"(
module asdata (clk, c2, d, q);
  input clk, c2, d;
  output q;
  wire n;
  XOR2_X1 x (.A(d), .B(clk), .Z(n));
  DFF_X1 r (.D(n), .CK(c2), .Q(q));
endmodule
)");
    // clk clocks nothing: it is data from its port on.
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "create_clock -name c2 -period 1 [get_ports c2]", "set_clock_latency -source 0.07 clk",
           "set_drive 1 [get_ports clk]"});
    const Slacks &s = f.slacks();
    const auto found = find_paths(s, {.from = f.set({"clk"}), .hold = false, .max_paths = every, .nworst = every});
    ASSERT_EQ(found.size(), 4u); // each edge of clk to each transition at r/D
    for (const TimingPath &p : found)
    {
        EXPECT_EQ(p.start, Fanin::Kind::source);
        EXPECT_EQ(f.name(p.points.front().vertex), "clk");
        ASSERT_EQ(p.launch_clock.size(), 1u);
        expect_near(p.launch_clock.front().arrival, 0.07 * ns);
        // The port's drive comes on top.
        EXPECT_GT(p.points.front().arrival, 0.07 * ns);
        double sum = 0;
        for (const PathPoint &x : p.points)
            sum += x.incr;
        EXPECT_NEAR(sum, p.check.arrival, 1e-20);
    }
    EXPECT_EQ(find_paths(s, {.from = f.set({"clk"}, le::StaRiseFall::RISE), .hold = false, .max_paths = every, .nworst = every}).size(), 2u);
}

TEST(Paths, IdealLatencyOnTheWay)
{
    Paths f("web", web);
    constrain(f);
    f.sdc({"set_ideal_network [get_pins x1/Z]", "set_ideal_latency 0.3 [get_pins g1/A]"});
    f.slacks();
    const auto all = f.all();
    EXPECT_EQ(compare(f, all, {.max_paths = every, .nworst = every}, "ideal"), all.size());
    const auto found = find_paths(*f.timed, {.through = {f.set({"g1/A"})}, .hold = false});
    ASSERT_FALSE(found.empty());
    const auto at = std::ranges::find_if(found.front().points, [&](const PathPoint &p) { return f.name(p.vertex) == "g1/A"; });
    ASSERT_NE(at, found.front().points.end());
    expect_near(at->incr, 0.3 * ns);
}

// Random logic between registers of two clocks, some of it fed by a clock.
TEST(Paths, RandomDesigns)
{
    for (unsigned seed = 1; seed <= 12; ++seed)
    {
        SCOPED_TRACE(seed);
        std::mt19937 random(seed);
        auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        std::vector<std::string> nets{"a", "b", "q0", "q1", "q2"};
        if (seed % 2)
            nets.push_back("ck");
        std::string body, wires;
        for (int i = 0; i < 9; ++i)
        {
            auto net = [&] { return nets[pick(nets.size())]; };
            wires += std::format("  wire n{};\n", i);
            switch (pick(4))
            {
            case 0:
                body += std::format("  XOR2_X1 g{0} (.A({1}), .B({2}), .Z(n{0}));\n", i, net(), net());
                break;
            case 1:
                body += std::format("  NAND2_X1 g{0} (.A({1}), .B({2}), .Z(n{0}));\n", i, net(), net());
                break;
            case 2:
                body += std::format("  MUX2_X1 g{0} (.I0({1}), .I1({2}), .S({3}), .Z(n{0}));\n", i, net(), net(), net());
                break;
            default:
                body += std::format("  INV_X1 g{0} (.A({1}), .Z(n{0}));\n", i, net());
            }
            nets.push_back(std::format("n{}", i));
        }
        for (int i = 0; i < 3; ++i)
        {
            wires += std::format("  wire q{};\n", i);
            body += std::format("  DFF_X1 r{0} (.D(n{1}), .CK({2}), .Q(q{0}));\n", i, 8 - i, i == 1 ? "cb" : "ck");
        }
        const std::string name = std::format("random{}", seed);
        Paths f(name, "module " + name + " (ck, cb, a, b, y);\n  input ck, cb, a, b;\n  output y;\n" + wires + body + "  BUF_X1 o (.A(n7), .Z(y));\nendmodule\n");
        f.sdc({"create_clock -name clk -period 1 [get_ports ck]", "create_clock -name two -period 1.5 [get_ports cb]",
               "set_input_delay 0.1 -clock clk [get_ports a]", "set_input_delay 0.3 -clock two -clock_fall [get_ports b]",
               "set_output_delay 0.2 -clock two [get_ports y]"});
        f.slacks();
        const auto all = f.all();
        ASSERT_FALSE(all.empty());
        EXPECT_EQ(compare(f, all, {.max_paths = every, .nworst = every}, "all"), all.size());
        compare(f, all, {.max_paths = 25, .nworst = 9, .unique_pins = true}, "unique");
        auto some = [&]
        {
            sta::sdc::CompiledTargets out;
            for (int i = 0; i < 3; ++i)
                out.instances.push_back(f.netlist->find_instance(std::format("g{}", pick(9))));
            return f.set(out, pick(3) == 0 ? le::StaRiseFall::RISE : le::StaRiseFall::BOTH);
        };
        for (int i = 0; i < 6; ++i)
        {
            PathQuery q{.through = {some(), some()}, .max_paths = 1 + pick(40), .nworst = 1 + pick(12)};
            if (i % 2)
                q.from = f.set({"a", "ck", "r1/CK"});
            compare(f, all, q, std::format("filtered {}", i));
            q.max_paths = q.nworst = every;
            compare(f, all, q, std::format("filtered {}, all", i));
        }
    }
}

// The way behind each of a clock's arrivals: its steps add up to it, from
// a source, or from a pin with a network latency of its own.
TEST(Paths, ClockWays)
{
    for (const char *design : {"multiclock", "gated", "web"})
    {
        SCOPED_TRACE(design);
        const bool own = design == std::string("web");
        Paths f(design, own ? web : "");
        if (own)
        {
            constrain(f);
            f.sdc({"set_clock_latency 0.4 [get_pins c2/A]"});
        }
        else if (design == std::string("gated"))
            f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk", "set_drive 1 [get_ports clk]"});
        else
            f.sdc({"create_clock -name a -period 1 [get_ports clk_a]",
                   "create_generated_clock -name half -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]", "set_propagated_clock [all_clocks]"});
        const auto clocks = f.arrivals();
        const auto &network = clocks->network();
        std::size_t ways = 0, restarts = 0;
        for (int c = 0; c < static_cast<int>(network.clocks().size()); ++c)
            for (int p = 0; p < static_cast<int>(network.points(c).size()); ++p)
                for (int mm : {early, late})
                    for (int ce : {rise, fall})
                        for (int rf : {rise, fall})
                        {
                            const auto way = clocks->way(c, p, mm, ce, rf);
                            const double end = clocks->raw(c, p, mm, ce, rf);
                            ASSERT_EQ(way.empty(), !is_set(end));
                            if (way.empty())
                                continue;
                            ++ways;
                            EXPECT_EQ(way.back().point, p);
                            EXPECT_EQ(way.back().rf, rf);
                            const ClockPoint &first = network.points(c)[static_cast<std::size_t>(way.front().point)];
                            EXPECT_TRUE(first.source || first.restart);
                            restarts += !first.source;
                            double at = clocks->raw(c, way.front().point, mm, ce, way.front().rf);
                            for (std::size_t i = 1; i < way.size(); ++i)
                            {
                                const auto &from = network.points(c)[static_cast<std::size_t>(way[i - 1].point)];
                                EXPECT_EQ(network.graph().edges()[way[i].edge].from, from.vertex);
                                if (from.propagated)
                                    at += clocks->delays_ptr()->edge(way[i].edge).delay[mm][way[i - 1].rf][way[i].rf];
                            }
                            EXPECT_NEAR(at, end, 1e-20);
                        }
        EXPECT_GT(ways, 20u);
        EXPECT_EQ(restarts > 0, own);
    }
}

// A generated clock's way from its first master: connected, and as late as
// its source latency.
TEST(Paths, GeneratedClockWays)
{
    const std::string ripple = R"(
module ripple2 (clk, d, q);
  input clk, d;
  output q;
  wire k, q1, b1, q2, n1, n2;
  CKBUF_X1 c (.A(clk), .Z(k));
  DFF_X1 f1 (.D(n1), .CK(k), .Q(q1));
  INV_X1 i1 (.A(q1), .Z(n1));
  CKBUF_X1 c1 (.A(q1), .Z(b1));
  DFF_X1 f2 (.D(n2), .CK(b1), .Q(q2));
  INV_X1 i2 (.A(q2), .Z(n2));
  DFF_X1 r (.D(d), .CK(q2), .Q(q));
endmodule
)";
    Paths f("ripple2", ripple);
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_clock_latency -source 0.1 clk", "set_drive 1 [get_ports clk]",
           "create_generated_clock -name div2 -source [get_ports clk] -divide_by 2 [get_pins f1/Q]",
           "create_generated_clock -name div4 -source [get_pins c1/A] -master_clock div2 -divide_by 2 [get_pins f2/Q]", "set_propagated_clock [all_clocks]"});
    f.slacks(); // for name()
    auto names = [&](const char *clock, int mm, int edge)
    {
        const auto a = f.arrivals();
        const auto &network = a->network();
        const int c = network.clock(clock);
        const auto way = a->source_way(c, 0, mm, edge);
        std::string out;
        for (std::size_t i = 0; i < way.steps.size(); ++i)
        {
            const auto &s = way.steps[i];
            out += (i ? " " : "") + f.name(s.vertex) + (s.rf == rise ? ":r" : ":f");
            if (i && s.edge != sta::graph::none)
            {
                EXPECT_EQ(network.graph().edges()[s.edge].from, way.steps[i - 1].vertex);
                EXPECT_EQ(network.graph().edges()[s.edge].to, s.vertex);
            }
            EXPECT_GE(s.arrival, i ? way.steps[i - 1].arrival : way.latency);
        }
        if (!way.steps.empty())
        {
            EXPECT_EQ(way.steps.back().arrival, a->source_latency(c, 0, mm, edge));
        }
        return out;
    };
    for (int mm : {early, late})
    {
        EXPECT_EQ(names("clk", mm, rise), "");
        EXPECT_EQ(names("div2", mm, rise), "clk:r c/A:r c/Z:r f1/CK:r f1/Q:r");
        EXPECT_EQ(names("div2", mm, fall), "clk:r c/A:r c/Z:r f1/CK:r f1/Q:f");
        EXPECT_EQ(names("div4", mm, fall), "clk:r c/A:r c/Z:r f1/CK:r f1/Q:r c1/A:r c1/Z:r f2/CK:r f2/Q:f");
    }
    expect_near(f.arrivals()->source_way(f.network()->clock("div4"), 0, late, rise).latency, 0.1 * ns);
    // A latency of its own replaces the way, for the cases it sets.
    f.sdc({"set_clock_latency -source -late 0.9 div2"});
    EXPECT_EQ(names("div2", late, rise), "");
    EXPECT_EQ(names("div2", early, rise), "clk:r c/A:r c/Z:r f1/CK:r f1/Q:r");
    EXPECT_EQ(names("div4", late, rise), "f1/Q:r c1/A:r c1/Z:r f2/CK:r f2/Q:r");
    expect_near(f.arrivals()->source_way(f.network()->clock("div4"), 0, late, rise).latency, 0.9 * ns);

    // Ideal clocks: no delays but the network latency at the divider's pin.
    Paths g("multiclock");
    g.sdc({"create_clock -name clk_a -period 1 [get_ports clk_a]", "set_clock_latency 0.4 clk_a", "set_clock_latency -source 0.1 clk_a",
           "create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]"});
    g.slacks();
    const auto a = g.arrivals();
    const auto way = a->source_way(a->network().clock("div2"), 0, late, rise);
    ASSERT_EQ(way.steps.size(), 3u);
    EXPECT_EQ(g.name(way.steps[1].vertex), "div/CK");
    expect_near(way.steps[0].arrival, 0.1 * ns);
    expect_near(way.steps[1].arrival, 0.5 * ns);
    expect_near(way.steps[2].arrival, 0.5 * ns);
}

// Constants and data stops cut paths off: none goes through them.
TEST(Paths, LeavesOutWhatIsCutOff)
{
    Paths f("web", web);
    constrain(f);
    f.slacks();
    const std::size_t before = f.all().size();
    f.sdc({"set_case_analysis 1 [get_ports b]", "set_sense -type data -stop_propagation -clocks clk [get_pins m1/S]"});
    f.slacks();
    const auto all = f.all();
    EXPECT_LT(all.size(), before);
    EXPECT_EQ(compare(f, all, {.max_paths = every, .nworst = every}, "cut"), all.size());
    compare(f, all, {.through = {f.set({"g1/Z"})}, .max_paths = 10, .nworst = 3}, "cut, filtered");
}

// Where paths start is kept with the arrivals: read, change one thing it
// depends on, read again; then undo, redo and undo.
TEST(Paths, StartsFollowEachDependency)
{
    Paths f("starts", R"(
module starts (clk, a, q);
  input clk, a;
  output q;
  wire k, n;
  CKBUF_X1 c (.A(clk), .Z(k));
  INV_X1 u (.A(a), .Z(n));
  DFF_X1 r (.D(n), .CK(k), .Q(q));
endmodule
)");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports a]"});
    double reference = 0, external = 0; // the parts of the last start read
    auto start = [&]
    {
        const Slacks &s = f.slacks();
        const auto found = find_paths(s, {.from = f.set({"a"}), .hold = false});
        EXPECT_EQ(found.size(), 1u);
        if (found.empty())
            return -1.0;
        // The start is the fan-in listed for the port, and the arrival there.
        const PathPoint &p = found.front().points.front();
        f.timed->arrivals().for_each_fanin(p.vertex,
                                           [&](const Fanin &x)
                                           {
                                               if (x.mm == late && x.rf == p.rf && x.tag == found.front().check.launch)
                                               {
                                                   EXPECT_EQ(x.before + x.delay, p.arrival);
                                               }
                                           });
        EXPECT_EQ(f.timed->arrivals().find(p.vertex, found.front().check.launch)->v[late][p.rf], p.arrival);
        reference = found.front().input_reference;
        external = found.front().input_external;
        EXPECT_LE(reference + external, p.arrival + 1e-20); // the rest is the drive
        return p.arrival;
    };
    enum class Part
    {
        reference,
        external,
        drive,
    };
    auto changes = [&](const char *command, double by, Part part)
    {
        SCOPED_TRACE(command);
        const double before = start(), reference_before = reference, external_before = external;
        f.sdc({command});
        const double after = start();
        // The whole change is in the one part.
        EXPECT_NEAR(reference - reference_before, part == Part::reference ? after - before : 0, 1e-20);
        EXPECT_NEAR(external - external_before, part == Part::external ? after - before : 0, 1e-20);
        if (by > 0)
        {
            EXPECT_NEAR(after - before, by * ns, 1e-20);
        }
        else
        {
            EXPECT_GT(after, before);
        }
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(start(), before);
        EXPECT_EQ(reference, reference_before);
        EXPECT_EQ(external, external_before);
        ASSERT_TRUE(f.session.write().redo());
        EXPECT_EQ(start(), after);
        ASSERT_TRUE(f.session.write().undo());
        EXPECT_EQ(start(), before);
    };
    changes("set_input_delay 0.25 -clock clk [get_ports a]", 0.15, Part::external);
    changes("set_drive 1 [get_ports a]", 0, Part::drive);
    changes("set_driving_cell -lib_cell INV_X1 [get_ports a]", 0, Part::drive);
    changes("set_clock_latency -source 0.05 clk", 0.05, Part::reference);
    changes("set_clock_latency 0.04 clk", 0.04, Part::reference);
    // Relative to a pin the clock's delays get to.
    f.sdc({"set_propagated_clock clk", "set_input_delay 0.1 -clock clk -reference_pin [get_pins c/Z] [get_ports a]"});
    EXPECT_GT(start(), 0.1 * ns);
    changes("set_load 0.05 [get_nets k]", 0, Part::reference);
    // With no clock: unconstrained starts, on and off.
    f.sdc({"old_undo_input_delay [get_ports a]"});
    auto unconstrained = [&](const char *value)
    {
        {
            le::ext::WriteView view = f.session.write("option");
            EXPECT_TRUE(sta::model::set_option(view, "timing_report_unconstrained", value));
        }
        int n = 0;
        const Slacks &s = f.slacks();
        s.arrivals().for_each_fanin(vertex(*f.network(), "a"), [&](const Fanin &x) { n += x.kind == Fanin::Kind::start && x.tag == 0; });
        return n;
    };
    EXPECT_EQ(unconstrained("false"), 0);
    EXPECT_EQ(unconstrained("true"), 4);
    EXPECT_EQ(unconstrained("false"), 0);
}

TEST(Paths, GivesUpAndSaysSo)
{
    // Every gate of a chain of XORs doubles the paths over the same pins.
    std::string body = "  wire q0;\n  DFF_X1 r (.D(d), .CK(clk), .Q(q0));\n";
    for (int i = 0; i < 12; ++i)
        body += std::format("  wire q{1};\n  XOR2_X1 x{0} (.A(q{0}), .B(d), .Z(q{1}));\n", i, i + 1);
    Paths f("xors", "module xors (clk, d, q);\n  input clk, d;\n  output q;\n" + body + "  DFF_X1 e (.D(q12), .CK(clk), .Q(q));\nendmodule\n");
    f.sdc({"create_clock -name clk -period 5 [get_ports clk]"});
    const Slacks &s = f.slacks();
    PathQuery q{.hold = false, .max_paths = 10, .nworst = 10, .unique_pins = true};
    sta::util::MessageLog log;
    ASSERT_EQ(find_paths(s, q, nullptr, &log).size(), 1u); // all 4096 looked at
    EXPECT_TRUE(log.counts().empty());
    q.skip_limit = 100;
    EXPECT_EQ(find_paths(s, q, nullptr, &log).size(), 1u);
    ASSERT_EQ(log.counts().size(), 1u);
    EXPECT_EQ(log.counts().front().id, "STA-SRC-026");
    // Nothing is missing when what is left is out of range anyway.
    sta::util::MessageLog quiet;
    q.slack_lesser_than = find_paths(s, {.hold = false}).front().slack() + 1e-18;
    q.skip_limit = 1;
    EXPECT_EQ(find_paths(s, q, nullptr, &quiet).size(), 1u);
    EXPECT_TRUE(quiet.counts().empty());
}

TEST(Paths, SameEveryTime)
{
    std::string ports, outs, body;
    for (int i = 0; i < 200; ++i)
    {
        ports += std::format(", o{}", i);
        outs += std::format("  output o{};\n", i);
        // Twins: equal slacks everywhere.
        body += std::format("  wire q{0}, n{0};\n  DFF_X1 r{0} (.D(o{0}), .CK(clk), .Q(q{0}));\n  NAND2_X1 g{0} (.A(q{0}), .B(d), .Z(n{0}));\n"
                            "  XOR2_X1 x{0} (.A(n{0}), .B(q{1}), .Z(o{0}));\n",
                            i, i ^ 1);
    }
    Paths f("twins", "module twins (clk, d" + ports + ");\n  input clk, d;\n" + outs + body + "endmodule\n");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_output_delay 0.2 -clock clk [all_outputs]"});
    const Slacks &s = f.slacks();
    auto list = [&](sta::util::Executor *executor)
    {
        std::vector<std::tuple<double, VertexId, int, VertexId, EdgeId>> out;
        for (const TimingPath &p : find_paths(s, {.through = {f.set({"d", "r5/Q", "r60/Q", "r61/Q", "r170/Q"})}, .max_paths = 300, .nworst = 7}, executor))
            for (const PathPoint &x : p.points)
                out.emplace_back(p.slack(), p.check.endpoint, x.rf, x.vertex, x.edge);
        return out;
    };
    const auto first = list(nullptr);
    EXPECT_GT(first.size(), 600u);
    for (int threads : {1, 3, 8})
    {
        sta::util::Executor executor(threads);
        EXPECT_EQ(list(&executor), first);
    }
    // Ties go by endpoint.
    const auto worst = find_paths(s, {.max_paths = every});
    for (std::size_t i = 1; i < worst.size(); ++i)
        if (worst[i].check.mm == worst[i - 1].check.mm && worst[i].slack() == worst[i - 1].slack())
        {
            EXPECT_LT(worst[i - 1].check.endpoint, worst[i].check.endpoint);
        }
}
