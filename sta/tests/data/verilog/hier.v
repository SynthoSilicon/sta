// hier: two levels of hierarchy, with mid instantiated twice (plan §7.2).
module leaf (clk, d, q);
  input clk, d;
  output q;
  wire n1;
  INV_X1 u_inv (.A(d), .Z(n1));
  DFF_X1 u_ff (.D(n1), .CK(clk), .Q(q));
endmodule

module mid (clk, d, q);
  input clk, d;
  output q;
  wire n1;
  leaf u_leaf (.clk(clk), .d(d), .q(n1));
  BUF_X1 u_buf (.A(n1), .Z(q));
endmodule

module hier (clk, d, q1, q2);
  input clk, d;
  output q1, q2;
  wire m1;
  mid u_mid1 (.clk(clk), .d(d), .q(m1));
  mid u_mid2 (.clk(clk), .d(m1), .q(q1));
  INV_X1 u_out (.A(m1), .Z(q2));
endmodule
