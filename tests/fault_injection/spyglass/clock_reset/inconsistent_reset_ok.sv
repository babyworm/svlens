module t_partial_reset (input logic clk_a, input logic arst_n, input logic d,
                        output logic q1, output logic q2);
  always_ff @(posedge clk_a or negedge arst_n)
    if (!arst_n) begin q1 <= 1'b0; q2 <= 1'b0; end
    else begin q1 <= d; q2 <= q1; end
endmodule
