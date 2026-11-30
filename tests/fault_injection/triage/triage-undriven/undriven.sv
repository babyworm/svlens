module child(input logic clk, input logic [3:0] a, output logic [3:0] y);
  always_ff @(posedge clk) y <= a;
endmodule
module top(input logic clk, output logic [3:0] y);
  logic [3:0] nodrv;
  child u(.clk(clk), .a(nodrv), .y(y));
endmodule
