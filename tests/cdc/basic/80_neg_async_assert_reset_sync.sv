// Test 80: textbook async-assert / sync-deassert reset synchronizer.
// rst_gen_q (clk_a) asynchronously resets the clk_b chain ff1 -> ff2;
// ff1 loads a constant and ff2 plainly copies ff1, so deassertion of
// ff2 is aligned with clk_b and the consumer may use it as its async
// reset. The chain stages are the protection, not an Ac_cdc06 defect
// (they used to draw one CAUTION each; the direct consumer in fixture
// 19 is the VIOLATION).
//
// Expected: 0 violations, 0 cautions, 0 infos, 0 crossings, exit 0.

module neg_async_assert_reset_sync (
    input  logic clk_a, input logic clk_b, input logic por_n,
    input  logic halt_req, output logic q
);
    logic rst_gen_q, ff1, ff2, consumer_q;
    always_ff @(posedge clk_a or negedge por_n)
        if (!por_n) rst_gen_q <= 1'b0; else rst_gen_q <= halt_req;
    always_ff @(posedge clk_b or negedge rst_gen_q)
        if (!rst_gen_q) begin ff1 <= 1'b0; ff2 <= 1'b0; end
        else begin ff1 <= 1'b1; ff2 <= ff1; end
    always_ff @(posedge clk_b or negedge ff2)
        if (!ff2) consumer_q <= 1'b0; else consumer_q <= ~consumer_q;
    assign q = consumer_q;
endmodule
