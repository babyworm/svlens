module t_mdp(input logic clk, input logic a, input logic b, output logic q);
  always @(posedge clk) q <= a ^ b;
endmodule
