// multiclock: two clocks, a divide-by-2 generated clock, and a clock mux
// (plan §7.2).
module multiclock (clk_a, clk_b, sel, d, out);
  input clk_a, clk_b, sel, d;
  output out;
  wire div_q, div_d, mux_ck, qa, qb, qm, n1;
  // Divide clk_a by two.
  DFF_X1 div (.D(div_d), .CK(clk_a), .Q(div_q));
  INV_X1 divinv (.A(div_q), .Z(div_d));
  // Choose clk_a or the divided clock.
  MUX2_X1 ckmux (.I0(clk_a), .I1(div_q), .S(sel), .Z(mux_ck));
  DFF_X1 ra (.D(d), .CK(clk_a), .Q(qa));
  DFF_X1 rm (.D(qa), .CK(mux_ck), .Q(qm));
  XOR2_X1 x1 (.A(qa), .B(qm), .Z(n1));
  DFF_X1 rb (.D(n1), .CK(clk_b), .Q(qb));
  BUF_X1 ob (.A(qb), .Z(out));
endmodule
