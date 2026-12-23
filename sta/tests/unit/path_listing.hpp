#pragma once
// Every path of a small design, found by walking back from each check on its
// own, to compare the path search and the exceptions with.

#include "search_fixture.hpp"

#include "search/paths.hpp"

#include <algorithm>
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
    // One whole path: its check, where it starts and its points in order.
    struct Whole
    {
        Check check;
        std::vector<Point> points;
        double arrival = 0;
        // Launched by a register or latch: the first point is its clock pin.
        bool launched = false;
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
                        w.launched = network.edge_kind(e) == ClockEdge::sequential;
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
