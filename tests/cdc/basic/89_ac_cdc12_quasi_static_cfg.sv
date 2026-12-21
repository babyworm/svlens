// Test 89: Positive pair for Ac_cdc12. A cfg_-named source crosses through
// a proper 2-FF synchronizer; the crossing is INFO and the quasi-static
// hint repeats it as a second INFO record.
//
// Expected: 0 violations, 0 cautions, 2 infos, 2 crossings.

module ac_cdc12_quasi_static_cfg (
    input logic clk_a,
    input logic clk_b,
    input logic rst_n,
    input logic d_i,
    output logic q_o
);
    logic cfg_mode_q, sync1;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) cfg_mode_q <= 1'b0;
        else cfg_mode_q <= d_i;

    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin
            sync1 <= 1'b0;
            q_o <= 1'b0;
        end else begin
            sync1 <= cfg_mode_q;
            q_o <= sync1;
        end
endmodule
