# multiclock: two primary clocks, a generated clock and a mux of clocks.
create_clock -name clk_a -period 1.0 [get_ports clk_a]
create_clock -name clk_b -period 1.5 -waveform {0 0.6} [get_ports clk_b]
create_generated_clock -name div2 -source [get_ports clk_a] -divide_by 2 [get_pins div/Q]
set_clock_groups -asynchronous -group {clk_a div2} -group clk_b
set_input_delay 0.1 -clock clk_a [get_ports {d sel}]
set_output_delay 0.2 -clock clk_b [get_ports out]
set_load 0.01 [get_ports out]
