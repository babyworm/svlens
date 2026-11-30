module sub_ff (input logic clk, input logic rst_n, input logic d, output logic q);
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d;
endmodule
module t_clk_float (input logic clk_a, input logic rst_n, input logic d, output logic q);
  sub_ff u_ff (.clk(clk_a), .rst_n(rst_n), .d(d), .q(q));
endmodule
