# mv: one clock across both domains.
create_clock -name clk -period 1.0 [get_ports clk]
set_input_delay 0.1 -clock clk [get_ports {d iso_en}]
set_output_delay 0.2 -clock clk [get_ports out]
set_load 0.01 [get_ports out]
