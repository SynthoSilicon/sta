#pragma once
// A design with constraints and the engine that times it, for the clock,
// case analysis and arrival tests, and the synthetic library's closed forms.

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "sdc_fixture.hpp"

#include <cmath>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sta::test
{
    using namespace sta::search;
    using namespace sta::delaycalc;
    using sta::netlist::Index;

    inline constexpr double ns = 1e-9, pf = 1e-12;

    // A closed-form table value: a + b·slew + c·load (ns, pF; slews 20-80 %).
    struct Linear
    {
        double a, b, c;
        double operator()(double slew, double load) const { return (a + b * slew / ns + c * load / pf) * ns; }
    };
    inline const Linear ckbuf_rise{0.029, 0.23, 2.3}, ckbuf_fall{0.027, 0.18, 1.9}, ckbuf_rise_t{0.016, 0.115, 4.6}, ckbuf_fall_t{0.014, 0.095, 3.6};
    inline const Linear inv_rise{0.023, 0.21, 2.1}, inv_fall{0.021, 0.16, 1.7};
    inline const Linear dff_rise{0.08, 0.12, 2.2}, dff_fall{0.07, 0.1, 1.8};
    inline constexpr double ck_cap = 0.0018 * pf, inv_cap = 0.002 * pf;

    struct Clocks : SdcFixture
    {
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        std::shared_ptr<sta::Engine> engine = sta::engine(ctx);
        le::StaScenarioId scenario;

        explicit Clocks(const std::string &design, const std::string &text = {}, const std::vector<std::string> &liberty_texts = {})
            : SdcFixture(design, text, liberty_texts)
        {
            le::ext::WriteView view = session.write("scenarios");
            scenario = (*sta::model::ensure_scenarios(view)).front();
        }

        void sdc(std::initializer_list<const char *> commands)
        {
            for (const char *command : commands)
            {
                auto result = run(command);
                EXPECT_TRUE(result) << command << ": " << (result ? "" : result.error().text);
            }
        }

        // Cells of the default corner vary by `ratio` of their delay.
        le::StaCellVariationId vary(double ratio, std::vector<std::string> cells = {}, le::StaEarlyLate early_late = le::StaEarlyLate::BOTH,
                                    le::StaRiseFall rf = le::StaRiseFall::BOTH)
        {
            le::ext::WriteView view = session.write("vary");
            const auto made = view.create_sta_cell_variation({.corner = view.root().get_sta_scenario(scenario)->corner, .cells = std::move(cells),
                                                              .early_late = early_late, .rf = rf, .ratio = ratio});
            EXPECT_TRUE(made) << (made ? "" : made.error());
            return made ? *made : le::StaCellVariationId{};
        }
        // Statistical timing, with cells that vary by different amounts early, late and by transition.
        void vary_all()
        {
            {
                le::ext::WriteView view = session.write("statistical");
                EXPECT_TRUE(sta::model::set_option(view, "statistical_timing", "true"));
            }
            vary(0.04);
            vary(0.3, {"XOR2*", "MUX2*"});
            vary(0.12, {"CKBUF*", "INV*"}, le::StaEarlyLate::LATE);
            vary(0.21, {"CKBUF*", "NAND*"}, le::StaEarlyLate::EARLY, le::StaRiseFall::RISE);
        }

        std::shared_ptr<const ClockArrivals> arrivals()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->clock_arrivals(view, scenario);
            EXPECT_TRUE(result) << (result ? "" : result.error().text);
            return result ? *result : nullptr;
        }

        std::shared_ptr<const ClockNetwork> network()
        {
            le::ext::ReadView view = session.read();
            return *engine->clock_network(view, mode);
        }

        std::uint64_t reported(std::string_view id) const
        {
            auto c = engine->messages().count(id);
            return c ? c->count : 0;
        }
    };

    inline sta::graph::VertexId vertex(const ClockNetwork &n, std::string_view pin)
    {
        const Index p = n.graph().netlist().find_pin(pin);
        EXPECT_NE(p, sta::netlist::none) << pin;
        return n.graph().vertex(p, true);
    }

    inline void expect_near(double actual, double expected) { EXPECT_NEAR(actual, expected, std::abs(expected) * 1e-9 + 1e-21); }
}
