// Test 71: with an SDC that defines only clk_a, the primary input clk_b
// still clocks flops (Clock_info03a). clk_a is constrained and silent.
//
// Expected: 0 violations, 1 CAUTION (Clock_info03a), 0 info, 1 crossing.
module sdc_missing_create_clock (
    input  logic clk_a,
    input  logic clk_b,
    input  logic rst_n,
    input  logic x,
    output logic za,
    output logic zb
);
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) za <= 1'b0;
        else        za <= x;
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) zb <= 1'b0;
        else        zb <= x;
endmodule
