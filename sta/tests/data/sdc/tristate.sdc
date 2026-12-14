# tristate: combinational paths through three-state drivers.
create_clock -name vclk -period 1.0
set_input_delay 0.1 -clock vclk [all_inputs]
set_output_delay 0.2 -clock vclk [get_ports out]
set_load 0.01 [get_ports out]
