// latchy: a flop -> latch -> latch -> flop pipeline on alternating phases,
// for time borrowing (plan §7.2).
module latchy (clk, d, out);
  input clk, d;
  output out;
  wire clkn, q0, n0, l1, n1, l2, n2;
  INV_X1 ckinv (.A(clk), .Z(clkn));
  DFF_X1 r0 (.D(d), .CK(clk), .Q(q0));
  BUF_X1 b0 (.A(q0), .Z(n0));
  LATCH_X1 la (.D(n0), .G(clkn), .Q(l1));
  INV_X1 i1 (.A(l1), .Z(n1));
  LATCH_X1 lb (.D(n1), .G(clk), .Q(l2));
  INV_X1 i2 (.A(l2), .Z(n2));
  DFF_X1 r3 (.D(n2), .CK(clk), .Q(out));
endmodule
