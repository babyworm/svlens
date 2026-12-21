// Test 86: Negative pair for Ac_cdc09. Same two clocks as fixture 85, but
// the clk_b side samples a registered data bit through a 2-FF synchronizer
// instead of the clock net, so Ac_cdc09 stays silent.
//
// Expected: 0 violations, 0 cautions, 1 info, 1 crossing.

module neg_ac_cdc09_data_sampled (
    input logic clk_a,
    input logic clk_b,
    input logic rst_n,
    input logic d_i,
    output logic q_o
);
    logic data_q, sync1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) data_q <= 1'b0;
        else data_q <= d_i;

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            sync1 <= 1'b0;
            q_o <= 1'b0;
        end else begin
            sync1 <= data_q;
            q_o <= sync1;
        end
endmodule
