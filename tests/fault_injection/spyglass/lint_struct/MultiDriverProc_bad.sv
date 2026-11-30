module t_mdp(input logic clk, input logic a, input logic b, output logic q);
  always @(posedge clk) q <= a;
  always @(posedge clk) q <= b;   // same variable driven from two processes
endmodule
