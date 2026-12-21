module sink(input wire [3:0] d, output wire y);
 assign y = ^d;
endmodule
module top(input logic clk, input wire [3:0] d, output logic [5:0] q);
 wire [7:0] a,b,c;
 assign a[3:0] = d;
 assign b[7:4] = d;
 assign c[3:0] = d;
 wire [5:0] t;
 sink first(a[3:0],t[0]), second(b[3:0],t[1]), third(c[3:0],t[2]);
 assign t[3] = ^a[7:4];
 assign t[4] = ^b[3:0];
 assign t[5] = ^c[3:0];
 always_ff @(posedge clk) q<=t;
endmodule
