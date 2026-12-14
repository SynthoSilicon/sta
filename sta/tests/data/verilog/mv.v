// mv: two voltage domains (core at 0.72 V, aon at 0.9 V) joined by a level
// shifter and an isolation cell; the power intent is in UPF (later issues)
// (plan §7.2).
module core_blk (clk, d, q);
  input clk, d;
  output q;
  wire n1;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(n1));
  BUF_X1 b1 (.A(n1), .Z(q));
endmodule

module aon_blk (clk, d, iso_en, q);
  input clk, d, iso_en;
  output q;
  wire ls_out, iso_out;
  LSLH_X1 u_ls (.A(d), .Z(ls_out));
  ISO_X1 u_iso (.A(ls_out), .ISO(iso_en), .Z(iso_out));
  AOBUF_X1 u_aob (.A(iso_out), .Z(q));
endmodule

module mv (clk, d, iso_en, out);
  input clk, d, iso_en;
  output out;
  wire core_q, aon_q;
  core_blk u_core (.clk(clk), .d(d), .q(core_q));
  aon_blk u_aon (.clk(clk), .d(core_q), .iso_en(iso_en), .q(aon_q));
  DFF_X1 r_out (.D(aon_q), .CK(clk), .Q(out));
endmodule
