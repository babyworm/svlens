// Test 70: a toggle flop output is used as a clock. svlens infers a
// divide-by-2 generated clock, but nothing declares it (Ac_cdc10, SpyGlass
// Clock_info01). The clock-enable alternative in the same module is not a
// finding.
//
// Expected: 0 violations, 1 CAUTION (Ac_cdc10), 0 info, 1 crossing.
module inferred_divided_clock (
    input  logic clk_a,
    input  logic rst_n,
    input  logic x,
    output logic z_div,
    output logic z_en
);
    logic div;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) div <= 1'b0;
        else        div <= ~div;

    always_ff @(posedge div or negedge rst_n)
        if (!rst_n) z_div <= 1'b0;
        else        z_div <= x;

    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n)   z_en <= 1'b0;
        else if (div) z_en <= x;
endmodule
