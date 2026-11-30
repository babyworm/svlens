module leaf(input logic clk, rst_n, output logic q);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 0; else q <= top.d;
endmodule
module top(input logic clk, rst_n, d, output logic [1:0] q);
  for (genvar i = 0; i < 2; i++) begin : g
    leaf u(.clk, .rst_n, .q(q[i]));
  end
endmodule
