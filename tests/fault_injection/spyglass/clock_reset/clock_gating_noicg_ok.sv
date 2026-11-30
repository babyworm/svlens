module icg (input logic clk, input logic en, input logic te, output logic gclk);
  logic en_l;
  always_latch if (!clk) en_l = en | te;
  assign gclk = clk & en_l;
endmodule

module t_gate (input logic clk_a, input logic en, input logic test_en, input logic rst_n,
               input logic d, output logic q);
  logic gclk;
  icg u_icg (.clk(clk_a), .en(en), .te(test_en), .gclk(gclk));
  always_ff @(posedge gclk or negedge rst_n)
    if (!rst_n) q <= 1'b0; else q <= d;
endmodule
