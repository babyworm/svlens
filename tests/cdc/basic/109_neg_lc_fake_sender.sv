// Test 109 (guard for 107): a module merely NAMED prim_lc_sender -- a
// plain register with no prim_flop inside -- feeding a real
// prim_lc_sync. The name alone does not prove a multirail encoding, so
// the wide-bus caution stays.
//
// Expected: 0 violations, 1 caution (Ac_cdc04 two_ff), 0 infos,
//           1 crossing.

package lc_multirail_pkg;
    parameter int TxWidth = 4;
    typedef enum logic [TxWidth-1:0] {On = 4'b1010, Off = 4'b0101} lc_tx_e;
    typedef logic [TxWidth-1:0] lc_tx_t;
endpackage

module prim_flop #(
    parameter int Width = 1,
    parameter logic [Width-1:0] ResetValue = '0
) (
    input  logic             clk_i,
    input  logic             rst_ni,
    input  logic [Width-1:0] d_i,
    output logic [Width-1:0] q_o
);
    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) q_o <= ResetValue;
        else         q_o <= d_i;
    end
endmodule

module prim_flop_2sync #(
    parameter int Width = 1,
    parameter logic [Width-1:0] ResetValue = '0
) (
    input  logic             clk_i,
    input  logic             rst_ni,
    input  logic [Width-1:0] d_i,
    output logic [Width-1:0] q_o
);
    logic [Width-1:0] sync_q;
    prim_flop #(.Width(Width), .ResetValue(ResetValue)) u_sync_1 (
        .clk_i, .rst_ni, .d_i, .q_o(sync_q));
    prim_flop #(.Width(Width), .ResetValue(ResetValue)) u_sync_2 (
        .clk_i, .rst_ni, .d_i(sync_q), .q_o);
endmodule

// Name only: a plain register, no hand-picked prim_flop holding the
// multirail encoding, so nothing proves this is an LC sender.
module prim_lc_sender (
    input  logic                   clk_i,
    input  logic                   rst_ni,
    input  lc_multirail_pkg::lc_tx_t lc_en_i,
    output lc_multirail_pkg::lc_tx_t lc_en_o
);
    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) lc_en_o <= lc_multirail_pkg::Off;
        else         lc_en_o <= lc_en_i;
    end
endmodule

module prim_lc_sync #(
    parameter int NumCopies = 1,
    parameter bit AsyncOn = 1
) (
    input  logic                   clk_i,
    input  logic                   rst_ni,
    input  lc_multirail_pkg::lc_tx_t lc_en_i,
    output lc_multirail_pkg::lc_tx_t [NumCopies-1:0] lc_en_o
);
    logic [lc_multirail_pkg::TxWidth-1:0] lc_en;
    if (AsyncOn) begin : gen_flops
        prim_flop_2sync #(
            .Width(lc_multirail_pkg::TxWidth),
            .ResetValue(lc_multirail_pkg::TxWidth'(lc_multirail_pkg::Off))
        ) u_prim_flop_2sync (
            .clk_i, .rst_ni, .d_i(lc_en_i), .q_o(lc_en));
    end else begin : gen_no_flops
        assign lc_en = lc_en_i;
    end
    for (genvar j = 0; j < NumCopies; j++) begin : gen_buffs
        assign lc_en_o[j] = lc_multirail_pkg::lc_tx_t'(lc_en);
    end
endmodule

module neg_lc_fake_sender (
    input  logic                   clk_src_i,
    input  logic                   rst_src_ni,
    input  logic                   clk_dst_i,
    input  logic                   rst_dst_ni,
    input  lc_multirail_pkg::lc_tx_t lc_en_i,
    input  logic [7:0]             data_i,
    output logic [7:0]             data_o
);
    lc_multirail_pkg::lc_tx_t lc_en;
    prim_lc_sender u_prim_lc_sender_hw_debug_en (
        .clk_i(clk_src_i), .rst_ni(rst_src_ni), .lc_en_i, .lc_en_o(lc_en));

    lc_multirail_pkg::lc_tx_t [0:0] lc_en_synced;
    prim_lc_sync u_lc_en_sync (
        .clk_i(clk_dst_i), .rst_ni(rst_dst_ni), .lc_en_i(lc_en),
        .lc_en_o(lc_en_synced));

    // Receiver decode: anything but the exact On encoding is disabled.
    logic en;
    assign en = (lc_en_synced[0] == lc_multirail_pkg::On);

    always_ff @(posedge clk_dst_i or negedge rst_dst_ni) begin
        if (!rst_dst_ni) data_o <= '0;
        else             data_o <= en ? data_i : '0;
    end
endmodule
