module sink(input wire [7:0] d, output wire y);
 assign y = ^d;
endmodule
module top(input logic clk, input wire [7:0] d, output logic [8:0] q);
 wire [3:0] m;
 wire [7:0] hi;
 wire [3:0] z = 4'bz;
 assign hi[3:0] = d[3:0];
 assign hi[7:4] = 4'bz;
 wire [8:0] t;
 sink a({m,4'b0000},t[0]), b({4'b0011,m},t[1]), c({m,4'bz},t[2]),
      e({m,4'bx},t[3]), f({m,z},t[4]), g({m,hi[7:4]},t[5]),
      h({m,hi[3:0]},t[6]), j({m,m},t[7]), k({4'b0000,d[3:0]},t[8]);
 always_ff @(posedge clk) q<=t;
endmodule
