# loop: the loop must be broken (or set_disable_timing'd) to time a -> out.
create_clock -name vclk -period 1.0
set_input_delay 0.1 -clock vclk [get_ports a]
set_output_delay 0.2 -clock vclk [get_ports out]
set_load 0.01 [get_ports out]
