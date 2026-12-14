# reg2reg: one clock, I/O delays, an async reset.
create_clock -name clk -period 1.0 [get_ports clk]
set_clock_uncertainty 0.02 [get_clocks clk]
set_input_delay 0.2 -clock clk [get_ports {a b rst_n}]
set_output_delay 0.3 -clock clk [get_ports out]
set_input_transition 0.05 [all_inputs]
set_load 0.01 [all_outputs]
