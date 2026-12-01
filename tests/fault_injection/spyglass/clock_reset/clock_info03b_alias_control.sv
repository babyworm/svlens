module clock_alias_leaf(input wire clk, input logic rst_n, d, output logic q);
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) q <= 1'b0;
    else q <= d;
endmodule
module clock_alias_wrapper(input wire clk, input logic rst_n, d, output logic q);
  wire renamed_clk = clk;
  clock_alias_leaf u_leaf(.clk(renamed_clk), .rst_n(rst_n), .d(d), .q(q));
endmodule
module clock_alias_top(input logic clk_system, rst_n, d, output logic q);
  clock_alias_wrapper u_wrap(.clk(clk_system), .rst_n(rst_n), .d(d), .q(q));
endmodule
