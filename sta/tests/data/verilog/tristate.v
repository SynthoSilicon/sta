// tristate: two three-state buffers driving one net (plan §7.2).
module tristate (a, b, en_a, en_b, out);
  input a, b, en_a, en_b;
  output out;
  wire bus;
  TBUF_X1 ta (.A(a), .EN(en_a), .Z(bus));
  TBUF_X1 tb (.A(b), .EN(en_b), .Z(bus));
  BUF_X1 ob (.A(bus), .Z(out));
endmodule
