#pragma once
// A design with a timing check of every kind.

#include <initializer_list>

namespace sta::test::every_check
{
    inline constexpr const char *const library = R"(library (checked) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (AFF_X1) { ff (IQ, IQN) { clocked_on : "CK"; next_state : "D"; }
    pin (CK) { direction : input; clock : true; capacitance : 0.0018; min_pulse_width_high : 0.35; min_pulse_width_low : 0.3; min_period : 0.9; }
    pin (D) { direction : input; capacitance : 0.0015;
      timing () { related_pin : "CK"; timing_type : setup_rising; rise_constraint (scalar) { values ("0.05"); } fall_constraint (scalar) { values ("0.06"); } }
      timing () { related_pin : "CK"; timing_type : hold_rising; rise_constraint (scalar) { values ("0.01"); } fall_constraint (scalar) { values ("0.02"); } } }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CK"; timing_type : rising_edge; timing_sense : non_unate; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.12"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } } }
  cell (TWO_X1) {
    pin (C1) { direction : input; clock : true; capacitance : 0.002; }
    pin (C2) { direction : input; clock : true; capacitance : 0.002;
      timing () { related_pin : "C1"; timing_type : skew_rising; rise_constraint (scalar) { values ("0.08"); } } } }
  cell (STILL_X1) {
    pin (CK) { direction : input; clock : true; capacitance : 0.002; }
    pin (H) { direction : input; capacitance : 0.002;
      timing () { related_pin : "CK"; timing_type : nochange_high_high; rise_constraint (scalar) { values ("0.03"); } fall_constraint (scalar) { values ("0.05"); } } } }
}
)";
    inline constexpr const char *const text = R"(
module AFF_X1 (CK, D, Q);
  input CK, D;
  output Q;
endmodule
module TWO_X1 (C1, C2);
  input C1, C2;
endmodule
module STILL_X1 (CK, H);
  input CK, H;
endmodule
module every_check (clk, rst_n, d, hold_still, out);
  input clk, rst_n, d, hold_still;
  output out;
  wire k, k1, k2, gk, a, b, n;
  CKBUF_X1 c0 (.A(clk), .Z(k));
  CKBUF_X1 c1 (.A(k), .Z(k1));
  CKBUF_X1 c2 (.A(k1), .Z(k2));
  DFFR_X1 r1 (.D(d), .CK(k), .RN(rst_n), .Q(a));
  AFF_X1 r2 (.D(a), .CK(k), .Q(b));
  NAND2_X1 gate (.A(k), .B(a), .Z(gk));
  NAND2_X1 g (.A(a), .B(b), .Z(n));
  DFF_X1 r3 (.D(n), .CK(gk), .Q(out));
  TWO_X1 two (.C1(k), .C2(k2));
  STILL_X1 still (.CK(k), .H(hold_still));
endmodule
)";
    inline constexpr std::initializer_list<const char *> constraints{"create_clock -name clk -period 0.8 -waveform {0 0.36} [get_ports clk]", "set_propagated_clock clk", "set_clock_latency -source -late 0.05 clk",
        "set_clock_latency -source -early 0.03 clk", "set_timing_derate -late 1.05", "set_timing_derate -early 0.95", "set_clock_jitter -clock clk -cycle 0.01 -duty_cycle 0.02",
        "set_input_delay 0.1 -clock clk [get_ports {d rst_n hold_still}]", "set_output_delay 0.1 -clock clk [get_ports out]", "set_input_transition 0.05 [all_inputs]",
        "set_data_check 0.02 -from [get_pins g/A] -to [get_pins g/B]"};
}
