module src8(output logic [7:0] o); assign o = 8'h5A; endmodule
module signed_src8(output logic signed [7:0] o); assign o = 8'sh5A; endmodule
module sink8(input logic [7:0] i); endmodule
module va_top;
  logic [7:0] a, b, c, e;
  logic [7:0] arr [4];
  src8 u_a(.o(a)); signed_src8 u_b(.o(b)); src8 u_c(.o(c)); src8 u_e(.o(e));
  assign arr = '{a, b, c, e};
  sink8 u_s0(.i(arr[0])); sink8 u_s3(.i(arr[3]));
endmodule
