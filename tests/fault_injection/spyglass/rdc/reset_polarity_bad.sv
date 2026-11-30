module rst_pol(input logic clk, rst, d0, d1, output logic q0, q1);
  always_ff @(posedge clk or posedge rst) if (rst) q0 <= 1'b0; else q0 <= d0;
  always_ff @(posedge clk or negedge rst) if (!rst) q1 <= 1'b0; else q1 <= d1;
endmodule
