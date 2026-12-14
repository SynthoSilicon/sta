// gated: an integrated clock-gating cell, and gating inferred from plain
// logic on the clock (plan §7.2).
module gated (clk, en, en2, d, out1, out2);
  input clk, en, en2, d;
  output out1, out2;
  wire gck, ngck, gck2, q1;
  ICG_X1 icg (.CK(clk), .E(en), .GCK(gck));
  DFF_X1 r1 (.D(d), .CK(gck), .Q(q1));
  DFF_X1 r2 (.D(q1), .CK(gck), .Q(out1));
  // clk AND en2, built from a NAND and an inverter.
  NAND2_X1 gate (.A(clk), .B(en2), .Z(ngck));
  INV_X1 gateinv (.A(ngck), .Z(gck2));
  DFF_X1 r3 (.D(q1), .CK(gck2), .Q(out2));
endmodule
