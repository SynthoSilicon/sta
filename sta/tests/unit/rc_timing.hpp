#pragma once
// A small design timed through the engine, with RC on some of its nets.

#include "delaycalc/delay_calc.hpp"
#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/scenario.hpp"

#include "sdc_fixture.hpp"

#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sta::test
{
    // The chain design in -> u1 -> n1 -> u2 -> n2 -> u3 (INV_X2) -> n3 -> u4
    // -> out, with RC written like an extractor would.
    struct RcTiming : SdcFixture
    {
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);
        le::StaScenarioId scenario;
        le::RcCornerId corner;
        le::NetParasiticsId n1_rc;

        explicit RcTiming(const std::string &design = "chain", const std::string &text = {}, const std::vector<std::string> &libs = {})
            : SdcFixture(design, text, libs)
        {
            {
                le::ext::WriteView view = session.write("scenarios");
                scenario = (*sta::model::ensure_scenarios(view)).front();
                corner = *view.create_rc_corner({.name = "typ"});
            }
            EXPECT_TRUE(run("set_input_transition 0.08 [all_inputs]"));
        }

        // near fF at the driver, r ohms, far fF at the load.
        le::NetParasiticsId wire(const std::string &net, const std::string &from, const std::string &to, double near, double r, double far,
                                 std::optional<le::RcCornerId> at = {})
        {
            le::ext::WriteView view = session.write("extract");
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t a = rc.add_node(), b = rc.add_node();
            add_pin(rc, a, from);
            add_pin(rc, b, to);
            rc.add_resistor(a, b, r);
            rc.add_capacitor(a, near * 1e-15);
            rc.add_capacitor(b, far * 1e-15);
            auto id = rc.create(view, at.value_or(corner), netlist->net_occurrence(netlist->find_net(net)), "mock");
            EXPECT_TRUE(id) << id.error();
            return *id;
        }
        void add_pin(le::ext::ParasiticsBuilder &rc, std::uint32_t node, const std::string &name) const
        {
            const netlist::Index pin = netlist->find_pin(name);
            if (netlist->pins()[pin].is_port())
                rc.add_port(node, le::OccurrenceOf<le::PortId>{netlist->pins()[pin].port, {}});
            else
                rc.add_pin(node, netlist->pin_occurrence(pin));
        }

        sta::Result<std::shared_ptr<const delaycalc::DelayCalc>> try_calc()
        {
            le::ext::ReadView view = session.read();
            return engine->delay_calc(view, scenario);
        }
        std::shared_ptr<const delaycalc::DelayCalc> calc()
        {
            auto result = try_calc();
            EXPECT_TRUE(result) << result.error().text;
            return result ? *result : nullptr;
        }

        sta::graph::VertexId vertex(std::string_view pin, const delaycalc::DelayCalc &dc) const
        {
            return dc.graph().vertex(dc.graph().netlist().find_pin(pin));
        }
        sta::graph::EdgeId edge_id(std::string_view from, std::string_view to, const delaycalc::DelayCalc &dc) const
        {
            sta::graph::EdgeId found = sta::graph::none;
            dc.graph().for_each_out(vertex(from, dc),
                                    [&](sta::graph::EdgeId e)
                                    {
                                        if (dc.graph().edges()[e].to == vertex(to, dc))
                                            found = e;
                                    });
            EXPECT_NE(found, sta::graph::none) << from << " -> " << to;
            return found;
        }
        const delaycalc::EdgeTiming &edge(std::string_view from, std::string_view to, const delaycalc::DelayCalc &dc) const { return dc.edge(edge_id(from, to, dc)); }

        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            auto set = sta::model::set_option(view, name, value);
            EXPECT_TRUE(set) << set.error().text;
        }
        std::uint64_t reported(std::string_view id) const
        {
            auto c = engine->messages().count(id);
            return c ? c->count : 0;
        }
    };
}
