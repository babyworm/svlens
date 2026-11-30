module src8(output logic [7:0] o);
  assign o = 8'h5A;
endmodule
module sink8(input logic [7:0] i);
endmodule
module signed_src8(output logic signed [7:0] o);
  assign o = 8'sh5A;
endmodule
module signed_sink8(input logic signed [7:0] i); endmodule
module pass_arr(input logic [7:0] d [4], output logic [7:0] q [4]);
  assign q = d;
endmodule
module sib_top;
  logic [7:0] a, b, c, e;
  logic [7:0] arr [4];
  logic [7:0] out [4];
  signed_src8 u_a(.o(a)); src8 u_b(.o(b)); src8 u_c(.o(c)); src8 u_e(.o(e));
  assign arr = '{a, b, c, e};
  pass_arr u_pass(.d(arr), .q(out));
  signed_sink8 u_s0(.i(out[0])); sink8 u_s1(.i(out[1])); sink8 u_s2(.i(out[2])); sink8 u_s3(.i(out[3]));
endmodule
