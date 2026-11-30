module src_a(input logic clk_a, rst_n, d, output logic q);
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
endmodule
module dst_b(input logic clk_b, rst_n, d, output logic q);
  always_ff @(posedge clk_b or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
endmodule
module top(input logic clk_a, clk_b, rst_n, din, output logic dout);
  logic s;
  src_a u_src(.clk_a, .rst_n, .d(din), .q(s));
  dst_b u_dst(.clk_b, .rst_n, .d(s), .q(dout));   // single capture flop: unsynchronized
endmodule
