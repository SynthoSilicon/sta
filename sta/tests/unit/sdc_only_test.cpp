// The SDC reader takes SDC and nothing else: its command table is compared,
// both ways, with the commands and options of the SDC format's versions 1.1
// to 2.2 (plan §12), so a command or an option that isn't SDC's can't be
// added without this failing.

#include "sdc/command_table.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    struct SdcCommand
    {
        const char *name;
        const char *options;            // that STA takes
        const char *not_taken = "";     // SDC's, but STA refuses them (STA-SDC-002)
    };

    const SdcCommand sdc[] = {
        // Units, names and scope.
        {"set_units", "-time -capacitance -resistance -voltage -current -power"},
        {"set_hierarchy_separator", ""},
        {"current_design", ""},
        {"current_instance", ""},
        // Objects.
        {"get_cells", "-hierarchical -hsc -regexp -nocase -of_objects"},
        {"get_pins", "-hierarchical -hsc -regexp -nocase -of_objects"},
        {"get_nets", "-hierarchical -hsc -regexp -nocase -of_objects"},
        {"get_ports", "-regexp -nocase", "-hierarchical"},
        {"get_clocks", "-regexp -nocase"},
        {"get_libs", "-regexp -nocase"},
        {"get_lib_cells", "-regexp -nocase", "-hsc"},
        {"get_lib_pins", "-regexp -nocase", "-hsc"},
        {"all_clocks", ""},
        {"all_inputs", "", "-level_sensitive -edge_triggered -clock"},
        {"all_outputs", "", "-level_sensitive -edge_triggered -clock"},
        {"all_registers",
         "-clock -rise_clock -fall_clock -cells -data_pins -clock_pins -async_pins -output_pins -level_sensitive -edge_triggered -master_slave",
         "-no_hierarchy -hsc -slave_clock_pins"},
        // Clocks.
        {"create_clock", "-name -period -waveform -add -comment"},
        {"create_generated_clock",
         "-name -source -master_clock -divide_by -multiply_by -duty_cycle -edges -edge_shift -invert -preinvert -combinational -add -comment"},
        {"set_clock_latency", "-rise -fall -min -max -source -early -late -clock -dynamic"},
        {"set_clock_uncertainty", "-from -rise_from -fall_from -to -rise_to -fall_to -setup -hold -rise -fall"},
        {"set_clock_transition", "-rise -fall -min -max"},
        {"set_propagated_clock", ""},
        {"set_clock_groups", "-name -asynchronous -logically_exclusive -physically_exclusive -allow_paths -group -comment"},
        {"set_clock_jitter", "-clock -cycle -duty_cycle"},
        {"set_sense", "-type -positive -negative -stop_propagation -pulse -clocks", "-non_unate -clock_leaf"},
        {"set_clock_sense", "-positive -negative -stop_propagation -pulse -clocks"}, // 1.7 to 2.0
        {"set_ideal_network", "-no_propagate"},
        {"set_ideal_latency", "-rise -fall -min -max"},
        {"set_ideal_transition", "-rise -fall -min -max"},
        {"set_clock_gating_check", "-setup -hold -rise -fall -high -low"},
        {"set_min_pulse_width", "-high -low"},
        {"set_max_time_borrow", ""},
        // Ports, limits and constants.
        {"set_input_delay",
         "-clock -clock_fall -level_sensitive -rise -fall -max -min -add_delay -reference_pin -network_latency_included -source_latency_included"},
        {"set_output_delay",
         "-clock -clock_fall -level_sensitive -rise -fall -max -min -add_delay -reference_pin -network_latency_included -source_latency_included"},
        {"set_load", "-min -max -pin_load -wire_load -subtract_pin_load -rise -fall"},
        {"set_driving_cell",
         "-lib_cell -library -pin -from_pin -rise -fall -min -max -dont_scale -no_design_rule -clock -clock_fall -input_transition_rise "
         "-input_transition_fall",
         "-multiply_by"},
        {"set_drive", "-rise -fall -min -max"},
        {"set_input_transition", "-rise -fall -min -max -clock -clock_fall"},
        {"set_fanout_load", ""},
        {"set_port_fanout_number", ""},
        {"set_resistance", "-min -max"},
        {"set_max_transition", "-clock_path -data_path -rise -fall"},
        {"set_max_capacitance", "-clock_path -data_path"},
        {"set_min_capacitance", ""},
        {"set_max_fanout", ""},
        {"set_case_analysis", ""},
        {"set_logic_zero", ""},
        {"set_logic_one", ""},
        {"set_logic_dc", ""},
        {"set_disable_timing", "-from -to"},
        {"set_data_check", "-from -rise_from -fall_from -to -rise_to -fall_to -setup -hold -clock", "-rise -fall"},
        {"set_timing_derate",
         "-early -late -rise -fall -cell_delay -net_delay -cell_check -clock -data -static -dynamic -increment -min_period -min_pulse_width "
         "-aocvm_guardband -pocvm_guardband -pocvm_coefficient_scale_factor -pocvm_subtract_sigma_factor_from_nominal",
         "-min -max"},
        // Exceptions and groups.
        {"set_false_path",
         "-setup -hold -rise -fall -from -rise_from -fall_from -to -rise_to -fall_to -through -rise_through -fall_through -comment"},
        {"set_multicycle_path",
         "-setup -hold -rise -fall -start -end -from -rise_from -fall_from -to -rise_to -fall_to -through -rise_through -fall_through -comment"},
        {"set_max_delay",
         "-rise -fall -from -rise_from -fall_from -to -rise_to -fall_to -through -rise_through -fall_through -ignore_clock_latency -comment -probe"},
        {"set_min_delay",
         "-rise -fall -from -rise_from -fall_from -to -rise_to -fall_to -through -rise_through -fall_through -ignore_clock_latency -comment -probe"},
        {"group_path",
         "-name -default -weight -from -rise_from -fall_from -to -rise_to -fall_to -through -rise_through -fall_through -comment"},
        // Conditions, voltages, power and area.
        {"set_operating_conditions", "-library -analysis_type -max -min -max_library -min_library -object_list"},
        {"set_wire_load_model", "-name -library -min -max"},
        {"set_wire_load_selection_group", "-library -min -max"},
        {"set_wire_load_mode", ""},
        {"set_wire_load_min_block_size", ""},
        {"set_voltage", "-min -object_list"},
        {"create_voltage_area", "-name -coordinate -guard_band_x -guard_band_y"},
        {"set_level_shifter_strategy", "-rule"},
        {"set_level_shifter_threshold", "-voltage -percent"},
        {"set_max_dynamic_power", ""},
        {"set_max_leakage_power", ""},
        {"set_max_area", ""},
        {"set_min_porosity", ""}, // to 2.1
    };

    std::set<std::string> words(const char *text)
    {
        std::istringstream in(text);
        std::set<std::string> out;
        for (std::string word; in >> word;)
            out.insert(word);
        return out;
    }
}

TEST(SdcOnly, CommandsAndOptions)
{
    const sta::sdc::CommandTable &table = sta::sdc::sdc_commands();
    std::vector<std::string> expected;
    for (const SdcCommand &command : sdc)
        expected.emplace_back(command.name);
    std::ranges::sort(expected);
    EXPECT_EQ(table.names(), expected);

    for (const SdcCommand &command : sdc)
    {
        const sta::sdc::Command *found = table.find(command.name);
        ASSERT_TRUE(found) << command.name;
        std::set<std::string> options;
        for (const sta::sdc::FlagSpec &flag : found->spec.flags)
            EXPECT_TRUE(options.insert(flag.name).second) << command.name << " " << flag.name << " twice";
        EXPECT_EQ(options, words(command.options)) << command.name;
        for (const std::string &option : words(command.not_taken))
            EXPECT_FALSE(options.contains(option)) << command.name << " " << option << " is taken now: move it to the options";
    }
}
