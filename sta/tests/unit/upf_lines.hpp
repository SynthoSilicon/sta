#pragma once
// Power intent in a test's design, a UPF command at a time; and that of the design mv.

#include "design_fixture.hpp"

#include <upf/reader.hpp>

#include <gtest/gtest.h>

#include <string_view>
#include <vector>

namespace sta::test
{
    // mv's core can be switched off; what leaves it goes through an isolation cell.
    inline const std::vector<std::string_view> mv_intent{
        "create_power_domain PD_AON -include_scope",
        "create_power_domain PD_CORE -elements {u_core}",
        "create_supply_port VDD_AON", "create_supply_net VDD_AON", "connect_supply_net VDD_AON -ports VDD_AON",
        "create_supply_port VDD_CORE", "create_supply_net VDD_CORE", "connect_supply_net VDD_CORE -ports VDD_CORE",
        "create_supply_port VSS", "create_supply_net VSS", "connect_supply_net VSS -ports VSS",
        "create_supply_net VDD_SW -domain PD_CORE",
        "create_supply_set SS_AON -function {power VDD_AON} -function {ground VSS}",
        "create_supply_set SS_CORE -function {power VDD_SW} -function {ground VSS}",
        "associate_supply_set SS_AON -handle PD_AON.primary",
        "associate_supply_set SS_CORE -handle PD_CORE.primary",
        "create_power_switch SW -domain PD_CORE -input_supply_port {vin VDD_CORE} -output_supply_port {vout VDD_SW} -control_port {sleep iso_en} -on_state {on vin {!sleep}}",
        "set_isolation iso -domain PD_CORE -applies_to outputs -clamp_value 0 -isolation_supply SS_AON -isolation_signal iso_en -isolation_sense high",
        "add_power_state -supply SS_AON -state {ON -supply_expr {power == {FULL_ON 0.9} && ground == {FULL_ON 0}}}",
        "add_power_state -supply SS_CORE -state {ON -supply_expr {power == {FULL_ON 0.72}}} -state {OFF -supply_expr {power == OFF}}",
        "add_power_state -domain PD_CORE -state {RUN -logic_expr {SS_CORE == ON && SS_AON == ON}} -state {SLEEP -logic_expr {SS_CORE == OFF && SS_AON == ON}}",
        "add_port_state VDD_AON -state {high 0.95} -state {low 0.85} -state {range 0.8 1.1}",
        "add_port_state VDD_CORE -state {nominal 0.7} -state {off off}",
        "create_pst modes -supplies {VDD_AON VDD_CORE}",
        "add_pst_state fast -pst modes -state {high nominal}",
        "add_pst_state sleep -pst modes -state {low off}",
        "add_pst_state range -pst modes -state {range nominal}",
        "add_pst_state any -pst modes -state {* nominal}",
    };

    inline void upf_lines(DesignFixture &f, const std::vector<std::string_view> &lines)
    {
        upf::Messages messages;
        le::ext::WriteView view = f.session.write("upf");
        for (const std::string_view line : lines)
        {
            const auto done = upf::exec(view, line, "t.upf:1", messages);
            ASSERT_TRUE(done) << line << ": " << upf::describe(done.error());
        }
    }
}
