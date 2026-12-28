// The upf extension's power intent, read from STA through its C++ API (STA-130).

#include "design_fixture.hpp"

#include "upf/intent.hpp"
#include "upf/reader.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string_view>
#include <variant>

TEST(PowerIntent, IsReadThroughTheUpfExtension)
{
    sta::test::DesignFixture f("mv");
    upf::Messages messages;
    {
        le::ext::WriteView view = f.session.write("upf");
        for (const std::string_view line :
             {"create_supply_net VDD_CORE", "create_supply_set SS_CORE -function {power VDD_CORE}", "create_power_domain PD_AON",
              "create_power_domain PD_CORE -elements {u_core} -supply {primary SS_CORE}", "add_power_state SS_CORE -state {ON -supply_expr {power == {FULL_ON 0.72}}}"})
        {
            const auto done = upf::exec(view, line, "mv.upf:1", messages);
            ASSERT_TRUE(done) << line << ": " << upf::describe(done.error());
        }
    }
    EXPECT_TRUE(messages.lines().empty());

    le::ext::ReadView view = f.session.read();
    const le::Root &root = view.root();
    const auto intent = upf::find_intent(root);
    ASSERT_TRUE(intent);
    EXPECT_EQ(root.get_upf_power_intent(*intent)->design, f.top);

    // From an instance to its domain, its power net and that net's voltage.
    const auto domains = root.get_upf_power_intent_domains(*intent);
    const auto core = std::ranges::find_if(domains, [&](le::UpfPowerDomainId id) { return root.get_upf_power_domain(id)->name == "PD_CORE"; });
    ASSERT_NE(core, domains.end());
    ASSERT_EQ(root.get_upf_power_domain(*core)->cells.size(), 1u);
    EXPECT_EQ(root.get_upf_power_domain(*core)->cells[0].id, root.get_instance_by_name(f.schematic, "u_core"));
    const auto power = upf::find_function(root, root.get_upf_supply_set_by_name("PD_CORE.primary"), "power");
    ASSERT_TRUE(power);
    EXPECT_EQ(upf::resolve_function(root, *power), upf::Supply(root.get_upf_supply_net_by_name("VDD_CORE")));
    const auto terms = root.get_upf_power_state_terms(root.get_upf_power_state_by_name("SS_CORE.ON"));
    ASSERT_EQ(terms.size(), 1u);
    EXPECT_EQ(root.get_upf_state_term(terms[0])->voltage, 0.72);
}
