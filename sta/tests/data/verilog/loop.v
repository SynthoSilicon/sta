// loop: a combinational loop through a NAND and an inverter (plan §7.2).
module loop (a, out);
  input a;
  output out;
  wire n1, n2;
  NAND2_X1 g1 (.A(a), .B(n2), .Z(n1));
  INV_X1 g2 (.A(n1), .Z(n2));
  BUF_X1 ob (.A(n1), .Z(out));
endmodule
