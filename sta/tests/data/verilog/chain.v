// chain: in -> four inverters -> out (plan §7.2).
module chain (in, out);
  input in;
  output out;
  wire n1, n2, n3;
  INV_X1 u1 (.A(in), .Z(n1));
  INV_X1 u2 (.A(n1), .Z(n2));
  INV_X2 u3 (.A(n2), .Z(n3));
  INV_X1 u4 (.A(n3), .Z(out));
endmodule
