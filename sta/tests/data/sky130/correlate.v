// A small design of our own on SKY130 cells, to compare STA with ngspice: a clock tree,
// registers with and without a reset, inverters, NANDs, a mux and a latch.
module correlate (clk, rst_n, d, e, out);
  input clk, rst_n, d, e;
  output out;
  wire ck, cka, ckb, ckn, q1, q2, q3, ql, n1, n2, n3, n4, x1;
  sky130_fd_sc_hd__clkbuf_2 ckroot (.A(clk), .X(ck));
  sky130_fd_sc_hd__clkbuf_1 ckl0 (.A(ck), .X(cka));
  sky130_fd_sc_hd__clkbuf_1 ckl1 (.A(ck), .X(ckb));
  sky130_fd_sc_hd__clkinv_1 ckl2 (.A(ck), .Y(ckn));
  sky130_fd_sc_hd__dfrtp_1 r1 (.CLK(cka), .D(d), .RESET_B(rst_n), .Q(q1));
  sky130_fd_sc_hd__dfxtp_1 r2 (.CLK(ckb), .D(e), .Q(q2));
  sky130_fd_sc_hd__nand2_1 g1 (.A(q1), .B(q2), .Y(n1));
  sky130_fd_sc_hd__inv_1 g2 (.A(n1), .Y(n2));
  sky130_fd_sc_hd__nand2_1 side (.A(n1), .B(q2), .Y(x1));
  sky130_fd_sc_hd__mux2_1 g3 (.A0(n2), .A1(x1), .S(q1), .X(n3));
  sky130_fd_sc_hd__dfxtp_1 r3 (.CLK(ckb), .D(n3), .Q(q3));
  sky130_fd_sc_hd__dlxtp_1 l1 (.D(q3), .GATE(ckn), .Q(ql));
  sky130_fd_sc_hd__inv_1 g4 (.A(ql), .Y(n4));
  sky130_fd_sc_hd__dfrtp_1 r4 (.CLK(cka), .D(n4), .RESET_B(rst_n), .Q(out));
endmodule

// The cells' ports.
module sky130_fd_sc_hd__clkbuf_1 (input A, output X);
endmodule
module sky130_fd_sc_hd__clkbuf_2 (input A, output X);
endmodule
module sky130_fd_sc_hd__clkinv_1 (input A, output Y);
endmodule
module sky130_fd_sc_hd__inv_1 (input A, output Y);
endmodule
module sky130_fd_sc_hd__nand2_1 (input A, B, output Y);
endmodule
module sky130_fd_sc_hd__mux2_1 (input A0, A1, S, output X);
endmodule
module sky130_fd_sc_hd__dfxtp_1 (input CLK, D, output Q);
endmodule
module sky130_fd_sc_hd__dfrtp_1 (input CLK, D, RESET_B, output Q);
endmodule
module sky130_fd_sc_hd__dlxtp_1 (input D, GATE, output Q);
endmodule
