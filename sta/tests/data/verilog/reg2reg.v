// reg2reg: input -> flop -> logic -> flop -> output, with an async reset
// (plan §7.2).
module reg2reg (clk, rst_n, a, b, out);
  input clk, rst_n, a, b;
  output out;
  wire q1, q2, n1, n2, ck1, tie1;
  CKBUF_X1 ckb (.A(clk), .Z(ck1));
  TIEHI_X1 tie (.Z(tie1));
  DFFR_X1 r1 (.D(a), .CK(ck1), .RN(rst_n), .Q(q1));
  DFF_X1  r2 (.D(b), .CK(ck1), .Q(q2));
  NAND2_X1 g1 (.A(q1), .B(q2), .Z(n1));
  AOI21_X1 g2 (.A1(n1), .A2(tie1), .B(q1), .Z(n2));
  DFFR_X1 r3 (.D(n2), .CK(ck1), .RN(rst_n), .Q(out));
endmodule
