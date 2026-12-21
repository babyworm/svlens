// Test 114 (FP pattern 5): SW register bank clocked by a divided
// branch captured in sibling branches of the same clock root,
// mirroring top_earlgrey spi_host0/1 (u_reg on clk_io_div4_peri,
// core on clk_io_peri / clk_io_div2_peri; 561 + 561 VIOLATIONs
// without SDC, divided CAUTIONs with the generated-clock SDC).
// clkmgr derives clk_io_div2_i / clk_io_div4_i from clk_io_i with
// prim_clock_div counter dividers and gates root/peri branches off
// each divided clock, so the three peri clocks share one structural
// root (clk_io_i).  That proves the clocks are harmonically
// related, NOT that the capture is safe: a div4 launch edge
// coincides with io/div2 capture edges, so setup/hold and phase
// still need STA review.  The crossings are therefore related-clock
// CAUTIONs (divided), not asynchronous VIOLATIONs and not INFO.
//
// Expected: 0 violations, 2 cautions, 0 infos, 2 crossings.

module prim_clock_div #(
    parameter int Divisor = 2
) (
    input  logic clk_i,
    input  logic rst_ni,
    output logic clk_o
);
    logic [1:0] cnt;
    logic       clk_int;
    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) begin
            cnt     <= '0;
            clk_int <= 1'b0;
        end else if (cnt >= (Divisor / 2 - 1)) begin
            cnt     <= '0;
            clk_int <= ~clk_int;
        end else begin
            cnt <= cnt + 1'b1;
        end
    end
    assign clk_o = clk_int;
endmodule

module prim_clock_gating (
    input  logic clk_i,
    input  logic en_i,
    output logic clk_o
);
    assign clk_o = clk_i & en_i;
endmodule

module divided_clock_structural (
    input  logic clk_io_i,
    input  logic rst_ni,
    input  logic en_i,
    input  logic d_i,
    output logic q_o,
    output logic q2_o
);
    logic clk_div4, clk_div2;
    logic clk_div4_peri, clk_io_peri, clk_div2_peri;
    prim_clock_div #(.Divisor(4)) u_div4 (
        .clk_i(clk_io_i), .rst_ni, .clk_o(clk_div4));
    prim_clock_div #(.Divisor(2)) u_div2 (
        .clk_i(clk_io_i), .rst_ni, .clk_o(clk_div2));
    prim_clock_gating u_cg4 (
        .clk_i(clk_div4), .en_i, .clk_o(clk_div4_peri));
    prim_clock_gating u_cg1 (
        .clk_i(clk_io_i), .en_i, .clk_o(clk_io_peri));
    prim_clock_gating u_cg2 (
        .clk_i(clk_div2), .en_i, .clk_o(clk_div2_peri));

    // SW register bank on the div4 peri branch.
    logic reg_q;
    always_ff @(posedge clk_div4_peri or negedge rst_ni)
        if (!rst_ni) reg_q <= 1'b0;
        else         reg_q <= d_i;

    // Core capture on the io and div2 peri branches, no synchronizer.
    always_ff @(posedge clk_io_peri or negedge rst_ni)
        if (!rst_ni) q_o <= 1'b0;
        else         q_o <= reg_q;
    always_ff @(posedge clk_div2_peri or negedge rst_ni)
        if (!rst_ni) q2_o <= 1'b0;
        else         q2_o <= reg_q;
endmodule
