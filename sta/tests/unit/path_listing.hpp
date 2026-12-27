#pragma once
// Every path of a small design, found by walking back from each check on its
// own, to compare the path search and the exceptions with.

#include "search_fixture.hpp"

#include "search/paths.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

namespace sta::test
{
    using sta::graph::EdgeId;
    using sta::graph::VertexId;

    inline bool is_set(double v) { return v == v; }

    struct Point
    {
        VertexId v;
        int rf;
        EdgeId edge;
        auto operator<=>(const Point &) const = default;
    };
    // How much less than its mean something is at so many standard deviations, from the
    // Cornish-Fisher expansion: with a skewness of 1 at most, and as much as doesn't make a variance count less than none.
    inline double deviation(double n, const sta::search::Spread &s)
    {
        if (!(s.variance > 0))
            return 0;
        const double sigma = std::sqrt(s.variance), most = n * n - 1 > 2.35 * n ? 2.35 * n / (n * n - 1) : 1;
        return sigma * (n + (n > 1 ? (n * n - 1) / 6 * std::clamp(s.third / (sigma * sigma * sigma), -most, most) : 0));
    }
    // One whole path: its check, where it starts and its points in order.
    struct Whole
    {
        Check check;
        std::vector<Point> points;
        double arrival = 0;
        sta::search::Spread spread;
        // Launched by a register or latch: the first point is its clock pin.
        bool launched = false;
        // Starts at a latch's data pin, where data came this much after it opened.
        double borrowed = 0;
        // A clock that branches off its network as data: its source.
        Point source{sta::graph::none, 0, sta::graph::none};

        double slack() const
        {
            const double mean = check.mm == late ? check.required - arrival : arrival - check.required;
            return mean - deviation(check.sigmas, spread + check.clock_spread + check.value_spread - check.shared_spread);
        }
        auto key() const { return std::tuple(check.mm, check.group, check.launch, check.clock, check.clock_edge, check.kind, points); }
    };

    struct Paths : Clocks
    {
        using Clocks::Clocks;
        std::shared_ptr<const Slacks> timed;
        // shared_clock_credit, and shared_clock_credit_edges either: what the listing's slack has.
        bool crpr = true, any_transition = false;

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
                w.spread = arrivals.spread(*here, mm, rf);
                return {w};
            }
            const Cases *ideal = arrivals.ideal_latency(v);
            for (EdgeId e : graph.in_edges(v))
            {
                const VertexId from = graph.edges()[e].from;
                if (graph.edges()[e].latch_d_q)
                {
                    if (mm == late && !t.clock_as_data && !t.no_latency)
                        for (int i : {rise, fall})
                            if (const auto [comes, borrowed] = through_latch(from, i, t); borrowed > 0 && is_set(clocks.data_delay(e, late, i, rf)))
                            {
                                Whole w;
                                w.points = {{from, i, sta::graph::none}, {v, rf, e}};
                                w.arrival = comes + clocks.data_delay(e, late, i, rf) + (ideal ? (*ideal)[late][rf] : 0.0);
                                w.spread = clocks.data_spread(e, late, i, rf);
                                w.borrowed = borrowed;
                                out.push_back(w);
                            }
                    continue;
                }
                for (int i : {rise, fall})
                {
                    const double delay = clocks.data_delay(e, mm, i, rf) + (ideal ? (*ideal)[mm][rf] : 0.0);
                    if (!is_set(delay))
                        continue;
                    const int point = t.clock < 0 ? -1 : network.point(t.clock, from);
                    auto start = [&](double at, const sta::search::Spread &spread)
                    {
                        if (!is_set(at))
                            return;
                        Whole w;
                        w.points = {{from, i, sta::graph::none}, {v, rf, e}};
                        w.arrival = at + delay;
                        w.spread = spread + clocks.data_spread(e, mm, i, rf);
                        w.launched = network.edge_kind(e) == ClockEdge::sequential;
                        if (t.clock_as_data)
                            w.source.v = network.clocks()[static_cast<std::size_t>(t.clock)].sources.front();
                        out.push_back(w);
                    };
                    if (network.edge_kind(e) == ClockEdge::sequential)
                    {
                        if (point >= 0 && !t.clock_as_data)
                            start(clocks.arrival(t.clock, point, mm, t.edge, i), clocks.spread(t.clock, point, mm, t.edge, i));
                        continue;
                    }
                    if (network.edge_kind(e) != ClockEdge::combinational && network.edge_kind(e) != ClockEdge::preset_clear)
                        continue;
                    for (Whole w : to(from, tag, mm, i))
                    {
                        w.points.push_back({v, rf, e});
                        w.arrival += delay;
                        w.spread += clocks.data_spread(e, mm, i, rf);
                        out.push_back(w);
                    }
                    if (t.clock_as_data && point >= 0 && network.points(t.clock)[static_cast<std::size_t>(point)].clock_path)
                        start(clocks.raw(t.clock, point, mm, t.edge, i), clocks.spread(t.clock, point, mm, t.edge, i));
                }
            }
            return out;
        }

        // Data at the data pin of a latch the edge `opened` opens (with a rising
        // enable), from every path there: when the worst comes, after that edge, and how
        // long after the latch opened. For loops, clock groups and exceptions
        // to look at apart. The edges are found by going over many cycles.
        std::pair<double, double> through_latch(VertexId data, int i, const Tag &opened) const
        {
            const Arrivals &arrivals = timed->arrivals();
            const auto &clocks = arrivals.clocks();
            const auto &network = clocks.network();
            const auto &to = network.clocks()[static_cast<std::size_t>(opened.clock)];
            double comes = 0, borrowed = 0;
            for (std::uint32_t c : arrivals.graph().checks_at(data))
            {
                const int point = network.point(opened.clock, arrivals.graph().checks()[c].related);
                if (point < 0)
                    continue;
                const double open = clocks.arrival(opened.clock, point, early, opened.edge, rise);
                const double close = clocks.arrival(opened.clock, point, late, 1 - opened.edge, fall) +
                                     deviation(clocks.sigmas(), clocks.spread(opened.clock, point, late, 1 - opened.edge, fall));
                if (!is_set(open))
                    continue;
                // The first time after `t` that the clock has this edge.
                const auto after = [&](double t, int edge)
                {
                    double out = to.waveform[static_cast<std::size_t>(edge)] - 100 * to.period;
                    while (out < t + 1e-6 * to.period)
                        out += to.period;
                    return out;
                };
                for (const Arrival &a : arrivals.at(data))
                {
                    const Tag tag = Arrivals::tag(a.tag);
                    if (tag.clock < 0 || tag.no_latency)
                        continue;
                    const auto &from = network.clocks()[static_cast<std::size_t>(tag.clock)];
                    double gap = 1;
                    for (int k = 0; k < 24; ++k)
                    {
                        const double launch = from.waveform[static_cast<std::size_t>(tag.edge)] + k * from.period;
                        gap = std::min(gap, after(launch, opened.edge) - launch);
                    }
                    const double latest = after(0, 1 - opened.edge) - after(0, opened.edge);
                    const double open_for = latest > 0 ? latest : latest + to.period;
                    std::vector<Whole> paths = this->to(data, a.tag, late, i);
                    // Statistical timing goes on with the worst mean and the largest variance and third moment.
                    if (clocks.sigmas() != 0 && !paths.empty())
                    {
                        paths.resize(1);
                        paths[0].arrival = a.v[late][i];
                        paths[0].spread = arrivals.spread(a, late, i);
                    }
                    for (const Whole &w : paths)
                    {
                        const double latest_there = w.arrival + deviation(clocks.sigmas(), w.spread) - gap;
                        if (const double t = std::min(latest_there, open_for + close); latest_there > open && t - open > borrowed)
                        {
                            comes = t;
                            borrowed = t - open;
                        }
                    }
                }
            }
            return {comes, borrowed};
        }

        // One pin on a clock's whole way from the first clock's source: the
        // way's own arrival, and the late one less the early one there (unset
        // past a divider), and the crosstalk in both.
        struct OnWay
        {
            VertexId v;
            int clock, edge, rf;
            double arrival, spread;
            double noise, noise_spread;
            sta::search::Spread varies;
        };
        double step_noise(EdgeId e, int mm, int rf) const
        {
            const auto &clocks = timed->arrivals().clocks();
            return e == sta::graph::none ? 0.0 : clocks.derates().crosstalk(*clocks.delays_ptr(), e, mm, rf, PathUse::clock);
        }
        // All the crosstalk on a clock's way to a point.
        double way_noise(int clock, int point, int mm, int edge, int rf) const
        {
            const auto &clocks = timed->arrivals().clocks();
            const auto way = clocks.way(clock, point, mm, edge, rf);
            double out = 0;
            if (way.empty())
                return out;
            if (const int k = clocks.source_index(clock, clocks.network().points(clock)[static_cast<std::size_t>(way.front().point)].vertex); k >= 0)
                for (const auto &s : clocks.source_way(clock, static_cast<std::size_t>(k), mm, edge).steps)
                    out += step_noise(s.edge, mm, s.rf);
            for (const auto &s : way)
                out += step_noise(s.edge, mm, s.rf);
            return out;
        }
        std::vector<OnWay> whole_way(int clock, VertexId v, int mm, int edge, int rf) const
        {
            const auto &clocks = timed->arrivals().clocks();
            const auto &network = clocks.network();
            std::vector<OnWay> out;
            double noise = 0;
            auto add = [&](int c, int point, VertexId at, int e, int r, double arrival, const sta::search::Spread &varies)
            {
                const double spread = point < 0 ? std::nan("") : clocks.raw(c, point, late, e, r) - clocks.raw(c, point, early, e, r);
                out.push_back({at, point < 0 ? -1 - c : c, e, r, arrival, spread, noise, point < 0 ? std::nan("") : way_noise(c, point, late, e, r) - way_noise(c, point, early, e, r), varies});
            };
            const auto way = clocks.way(clock, network.point(clock, v), mm, edge, rf);
            const VertexId first = network.points(clock)[static_cast<std::size_t>(way.front().point)].vertex;
            if (const int k = clocks.source_index(clock, first); k >= 0)
            {
                const auto master = clocks.source_way(clock, static_cast<std::size_t>(k), mm, edge);
                for (std::size_t i = 0; i + 1 < master.steps.size(); ++i)
                {
                    noise += step_noise(master.steps[i].edge, mm, master.steps[i].rf);
                    add(master.steps[i].clock, master.steps[i].point, master.steps[i].vertex, master.steps[i].clock_edge, master.steps[i].rf, master.steps[i].arrival, master.steps[i].spread);
                }
                if (!master.steps.empty())
                    noise += step_noise(master.steps.back().edge, mm, master.steps.back().rf);
            }
            for (const auto &s : way)
            {
                noise += step_noise(s.edge, mm, s.rf);
                add(clock, s.point, network.points(clock)[static_cast<std::size_t>(s.point)].vertex, edge, s.rf, clocks.raw(clock, s.point, mm, edge, s.rf), clocks.spread(clock, s.point, mm, edge, s.rf));
            }
            return out;
        }
        // What clock reconvergence pessimism removal gives one path back (but for
        // -dynamic latency and an ideal clock's own latency at one same pin).
        double credit(const Whole &w) const
        {
            const Check &c = w.check;
            if (!w.launched || c.clock < 0 || c.clock_vertex == sta::graph::none || c.no_latency)
                return 0;
            const Tag tag = Arrivals::tag(c.launch);
            const auto launch = whole_way(tag.clock, w.points.front().v, c.mm, tag.edge, w.points.front().rf);
            const auto capture = whole_way(c.clock, c.clock_vertex, 1 - c.mm, c.clock_edge, c.clock_rf);
            double out = 0;
            // The last that counts stays.
            for (const OnWay &a : launch)
                for (const OnWay &b : capture)
                {
                    if (a.v != b.v || a.clock != b.clock || (a.rf != b.rf && !any_transition))
                        continue;
                    // Crosstalk is given back only between one and the same edge.
                    const double kept = c.same_edge && a.edge == b.edge ? 0 : 1;
                    if (a.rf == b.rf && a.edge == b.edge)
                        out = std::max(0.0, (c.mm == late ? 1 : -1) * (a.arrival - b.arrival - kept * (a.noise - b.noise)));
                    else if (a.clock >= 0)
                        out = std::max(0.0, std::min(a.spread - kept * a.noise_spread, b.spread - kept * b.noise_spread));
                }
            return out;
        }

        // The spread of the part both clocks go through alike, counted in each.
        sta::search::Spread shared_spread(const Whole &w) const
        {
            const Check &c = w.check;
            if (!w.launched || c.clock < 0 || c.clock_vertex == sta::graph::none || c.no_latency)
                return {};
            const Tag tag = Arrivals::tag(c.launch);
            sta::search::Spread out;
            for (const OnWay &a : whole_way(tag.clock, w.points.front().v, c.mm, tag.edge, w.points.front().rf))
                for (const OnWay &b : whole_way(c.clock, c.clock_vertex, 1 - c.mm, c.clock_edge, c.clock_rf))
                    if (a.v == b.v && a.clock == b.clock && a.rf == b.rf && a.edge == b.edge)
                        out = a.varies + b.varies;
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
                                              if (crpr)
                                                  w.check.add_credit(credit(w), w.check.sigmas == 0 ? sta::search::Spread{} : shared_spread(w));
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

    inline bool matches(const Whole &w, const PathQuery &q)
    {
        const Tag launch = Arrivals::tag(w.check.launch);
        const Point &start = w.points.front();
        // From a register's output on, for one named as such.
        std::size_t at = 0;
        if (q.from && !q.from->has(start.v, start.rf) && !q.from->has_clock(launch.clock, launch.edge) &&
            !(w.source.v != sta::graph::none && (q.from->has(w.source.v, launch.edge))))
        {
            if (!w.launched || !q.from->has_output(w.points[1].v, w.points[1].rf))
                return false;
            at = 1;
        }
        if (q.to && !q.to->has(w.points.back().v, w.points.back().rf) && !q.to->has_clock(w.check.clock, w.check.clock_edge))
            return false;
        // Some way of picking a point for each set, in order.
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

    // Reconverging logic between three registers, two clocks on one port, a
    // third on another, a clock as a mux's select, inputs and outputs.
    inline const char *const web = R"(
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
    inline void constrain(Paths &f)
    {
        f.sdc({"create_clock -name clk -period 1 [get_ports ck]", "create_clock -name slow -period 1.5 -waveform {0.2 0.9} -add [get_ports ck]",
               "create_clock -name other -period 0.75 [get_ports cb]", "set_propagated_clock clk", "set_clock_latency 0.1 other",
               "set_clock_latency -source -early 0.02 clk", "set_clock_latency -source -late 0.05 clk", "set_input_delay 0.1 -clock clk [get_ports a]",
               "set_input_delay -rise 0.23 -clock slow -clock_fall [get_ports b]", "set_output_delay 0.2 -clock other [get_ports y]",
               "set_output_delay -max 0.15 -clock clk [get_ports z]", "set_clock_uncertainty 0.01 [all_clocks]"});
    }
}
