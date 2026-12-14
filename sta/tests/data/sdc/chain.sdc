# chain: a combinational path timed against a virtual clock.
create_clock -name vclk -period 1.0
set_input_delay 0.1 -clock vclk [get_ports in]
set_output_delay 0.2 -clock vclk [get_ports out]
set_input_transition 0.05 [get_ports in]
set_load 0.01 [get_ports out]
