module sink(input wire [7:0] d, output wire y);
 assign y = |d;
endmodule
module top(input logic clk, input wire [3:0] d, output logic [4:0] q);
 wire [3:0] none, lo;
 wire [4:0] t;
 assign lo[1:0] = d[1:0];
 sink a({2{none}},t[0]), b({2{lo}},t[1]), c({2{d}},t[2]),
      e({4{none[1:0]}},t[3]), f({2{d[3:2],none[1:0]}},t[4]);
 always_ff @(posedge clk) q<=t;
endmodule
