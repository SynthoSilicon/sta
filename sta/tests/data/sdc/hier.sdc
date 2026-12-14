# hier: hierarchical pin names reach into both instances of mid.
create_clock -name clk -period 1.0 [get_ports clk]
set_input_delay 0.1 -clock clk [get_ports d]
set_output_delay 0.2 -clock clk [get_ports {q1 q2}]
set_false_path -to [get_pins u_mid2/u_leaf/u_ff/D]
set_load 0.01 [all_outputs]
