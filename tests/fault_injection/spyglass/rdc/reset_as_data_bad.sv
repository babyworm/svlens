module rst_data(input logic clk, rst_n, d, output logic q, output logic y);
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) q <= 1'b0; else q <= d;
  assign y = d & rst_n;
endmodule
