# latchy: one clock; latches open on opposite phases.
create_clock -name clk -period 2.0 [get_ports clk]
set_input_delay 0.2 -clock clk [get_ports d]
set_output_delay 0.2 -clock clk [get_ports out]
set_load 0.01 [get_ports out]
