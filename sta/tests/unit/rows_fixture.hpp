#pragma once
// Two coupled nets of a timed design, for the crosstalk and glitch tests.

#include "model/analysis.hpp"
#include "search_fixture.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <format>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace sta::test
{
    using graph::EdgeId;
    using graph::VertexId;

    // Extracts a net with one load, coupled there to `other`: `coupling` and `unknown` (to nobody knows what) in fF.
    inline le::NetParasiticsId coupled_wire(Clocks &f, le::RcCornerId corner, const std::string &net, const std::string &from, const std::string &to, le::NetParasiticsId other, double coupling,
                                            double ohms = 400, double unknown = 0)
    {
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        const std::uint32_t x = rc.add_node(), y = rc.add_node();
        const Index first = f.netlist->find_pin(from);
        if (f.netlist->pins()[first].is_port())
            rc.add_port(x, {f.netlist->pins()[first].port, {}});
        else
            rc.add_pin(x, f.netlist->pin_occurrence(first));
        rc.add_pin(y, f.netlist->pin_occurrence(f.netlist->find_pin(to)));
        rc.add_resistor(x, y, ohms);
        rc.add_capacitor(x, 0.003 * pf);
        rc.add_capacitor(y, 0.003 * pf);
        if (coupling > 0)
            rc.add_coupling(y, other, 0, coupling * 0.001 * pf);
        if (unknown > 0)
            rc.add_coupling(y, {}, 0, unknown * 0.001 * pf);
        const auto made = rc.create(view, corner, f.netlist->net_occurrence(f.netlist->find_net(net)), "mock");
        EXPECT_TRUE(made);
        return *made;
    }

    // Two rows of inverters: a -> v -> ya and b -> g -> yb, with v and g
    // coupled over some wire.
    inline const char *const two_rows = "module rows (a, b, ya, yb);\n  input a, b;\n  output ya, yb;\n  wire v, g;\n"
                                        "  INV_X1 u1 (.A(a), .Z(v));\n  INV_X1 u2 (.A(v), .Z(ya));\n"
                                        "  INV_X1 w1 (.A(b), .Z(g));\n  INV_X1 w2 (.A(g), .Z(yb));\nendmodule\n";

    struct Rows : Clocks
    {
        le::RcCornerId corner;
        le::NetParasiticsId neighbour;

        explicit Rows(bool known = true, const std::vector<std::string> &liberty_texts = {}) : Clocks("rows", two_rows, liberty_texts)
        {
            corner = *session.write("corner").create_rc_corner({.name = "typ"});
            neighbour = known ? wire("g", "w1/Z", "w2/A", {}, 0) : le::NetParasiticsId{};
            wire("v", "u1/Z", "u2/A", neighbour, 6);
            sdc({"create_clock -name c -period 10", "set_input_transition 0.05 [get_ports {a b}]"});
            at(1, 1);
        }
        Rows(const std::string &design, const std::string &text) : Clocks(design, text), corner(*session.write("corner").create_rc_corner({.name = "typ"})) {}

        le::NetParasiticsId wire(const char *net, const char *from, const char *to, le::NetParasiticsId other, double coupling, double ohms = 400, double unknown = 0)
        {
            return coupled_wire(*this, corner, net, from, to, other, coupling, ohms, unknown);
        }

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(model::set_option(view, name, value));
        }
        // When the two rows' inputs switch.
        void at(double a, double b)
        {
            sdc({std::format("set_input_delay {} -clock c [get_ports a]", a).c_str(), std::format("set_input_delay {} -clock c [get_ports b]", b).c_str()});
        }
        std::shared_ptr<const Arrivals> data()
        {
            const le::ext::ReadView view = session.read();
            const auto result = engine->arrivals(view, scenario);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return *result;
        }
        std::shared_ptr<const DelayCalc> delays() { return data()->clocks().delays_ptr(); }
        static EdgeId edge(const DelayCalc &d, const char *to)
        {
            const auto &graph = d.graph();
            return graph.in_edges(graph.vertex(graph.netlist().find_pin(to), false)).front();
        }
        CrosstalkDelta delta(const char *to)
        {
            const auto d = delays();
            const CrosstalkDelta *found = d->crosstalk(edge(*d, to));
            return found ? *found : CrosstalkDelta{};
        }
        double arrival(const char *pin, int mm, int rf)
        {
            const auto a = data();
            const VertexId v = a->graph().vertex(a->graph().netlist().find_pin(pin), false);
            const auto here = a->at(v);
            return here.empty() ? -1 : here.front().v[mm][rf];
        }
    };

    // v (a -> u1 -> v -> u2) beside g0, g1, ... (b0 -> w0 -> g0 -> x0), `farads` fF coupled to each. Of v's
    // capacitance 6 fF are to ground, and about 2 in its load.
    struct Crowd : Rows
    {
        explicit Crowd(const std::vector<double> &farads, const std::string &name = "crowd") : Rows(name, text(name, farads.size()))
        {
            sdc({"create_clock -name c -period 10", "set_input_transition 0.05 [all_inputs]", "set_input_delay 1 -clock c [all_inputs]"});
            for (std::size_t i = 0; i < farads.size(); ++i)
                beside.push_back(wire(std::format("g{}", i).c_str(), std::format("w{}/Z", i).c_str(), std::format("x{}/A", i).c_str(), {}, 0));
            couple(farads);
            option("crosstalk", "1");
        }
        static std::string text(const std::string &name, std::size_t n)
        {
            std::string in = "a", body;
            for (std::size_t i = 0; i < n; ++i)
            {
                in += std::format(", b{}", i);
                body += std::format("  wire g{0};\n  INV_X1 w{0} (.A(b{0}), .Z(g{0}));\n  INV_X1 x{0} (.A(g{0}), .Z());\n", i);
            }
            return "module " + name + " (" + in + ", ya);\n  input " + in + ";\n  output ya;\n  wire v;\n  INV_X1 u1 (.A(a), .Z(v));\n  INV_X1 u2 (.A(v), .Z(ya));\n" + body + "endmodule\n";
        }
        // In turn at the driver's and the load's end of v.
        void couple(const std::vector<double> &farads)
        {
            le::ext::WriteView view = session.write("extract");
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t x = rc.add_node(), y = rc.add_node();
            rc.add_pin(x, netlist->pin_occurrence(netlist->find_pin("u1/Z")));
            rc.add_pin(y, netlist->pin_occurrence(netlist->find_pin("u2/A")));
            rc.add_resistor(x, y, 400);
            for (const std::uint32_t node : {x, y})
                rc.add_capacitor(node, 0.003 * pf);
            for (std::size_t i = 0; i < farads.size(); ++i)
                if (farads[i] > 0)
                    rc.add_coupling(i % 2 ? x : y, beside[i], 0, farads[i] * 0.001 * pf);
            EXPECT_TRUE(rc.create(view, corner, netlist->net_occurrence(netlist->find_net("v")), "mock"));
        }
        std::vector<le::NetParasiticsId> beside;
    };

    // The report's lines that have `what`, split at spaces.
    inline std::vector<std::vector<std::string>> lines(const std::string &text, const std::string &what)
    {
        std::vector<std::vector<std::string>> out;
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);)
            if (line.find(what) != std::string::npos)
            {
                std::istringstream words(line);
                out.emplace_back(std::istream_iterator<std::string>(words), std::istream_iterator<std::string>());
            }
        return out;
    }
}
