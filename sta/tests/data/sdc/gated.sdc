# gated: one clock, gated by an ICG and by logic.
create_clock -name clk -period 1.0 [get_ports clk]
set_input_delay 0.2 -clock clk [get_ports {en en2 d}]
set_output_delay 0.2 -clock clk [get_ports {out1 out2}]
set_load 0.01 [all_outputs]
