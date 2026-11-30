module sync2(input logic clk, rst_n, d, output logic q);
  logic m;
  always_ff @(posedge clk or negedge rst_n) if (!rst_n) {q,m} <= 2'b0; else {q,m} <= {m,d};
endmodule
module top(input logic clk_a, clk_b, rst_n, inc, output logic [3:0] cnt_b);
  logic [3:0] cnt, gray;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) cnt <= '0; else if (inc) cnt <= cnt + 4'd1;
  always_ff @(posedge clk_a or negedge rst_n) if (!rst_n) gray <= '0; else gray <= cnt ^ (cnt >> 1);
  for (genvar i = 0; i < 4; i++) begin : g
    sync2 u_s(.clk(clk_b), .rst_n, .d(gray[i]), .q(cnt_b[i]));  // gray-coded, registered before crossing
  end
endmodule
