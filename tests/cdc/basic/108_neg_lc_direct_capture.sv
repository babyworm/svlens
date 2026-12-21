// Test 108 (negative pair for 107): the same prim_lc_sender output
// captured in the destination domain WITHOUT a prim_lc_sync receiver.
// (a) sram_ctrl-style combinational equality decode feeding a capture
//     flop (the top_earlgrey hw_debug_en -> en_ifetch path),
// (b) direct capture of the raw multirail bus,
// (c) a prim_lc_sync with AsyncOn=0, i.e. a combinational pass-through.
// The multirail encoding alone is not synchronization: all three stay
// VIOLATION.
//
// Expected: 3 violations, 0 cautions, 0 infos, 3 crossings.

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

module prim_lc_sender (
    input  logic                   clk_i,
    input  logic                   rst_ni,
    input  lc_multirail_pkg::lc_tx_t lc_en_i,
    output lc_multirail_pkg::lc_tx_t lc_en_o
);
    logic [lc_multirail_pkg::TxWidth-1:0] lc_en_out;
    prim_flop #(
        .Width(lc_multirail_pkg::TxWidth),
        .ResetValue(lc_multirail_pkg::TxWidth'(lc_multirail_pkg::Off))
    ) u_prim_flop (
        .clk_i,
        .rst_ni,
        .d_i(lc_multirail_pkg::TxWidth'(lc_en_i)),
        .q_o(lc_en_out)
    );
    assign lc_en_o = lc_multirail_pkg::lc_tx_t'(lc_en_out);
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

module neg_lc_direct_capture (
    input  logic                   clk_src_i,
    input  logic                   rst_src_ni,
    input  logic                   clk_dst_i,
    input  logic                   rst_dst_ni,
    input  lc_multirail_pkg::lc_tx_t lc_en_i,
    input  logic [7:0]             data_i,
    output logic [7:0]             decoded_o,
    output logic [3:0]             direct_o,
    output logic [7:0]             passthrough_o
);
    lc_multirail_pkg::lc_tx_t lc_en;
    prim_lc_sender u_prim_lc_sender_hw_debug_en (
        .clk_i(clk_src_i), .rst_ni(rst_src_ni), .lc_en_i, .lc_en_o(lc_en));

    // (a) Combinational equality decode, no synchronizer (sram_ctrl).
    logic [2:0] en_ifetch;
    assign en_ifetch = (lc_en == lc_multirail_pkg::On) ? 3'b101 : 3'b010;
    logic en_decoded;
    assign en_decoded = (en_ifetch == 3'b101);

    // (c) prim_lc_sync with the synchronizer flops parameterized out.
    lc_multirail_pkg::lc_tx_t [0:0] lc_en_passthrough;
    prim_lc_sync #(.AsyncOn(0)) u_lc_en_sync (
        .clk_i(clk_dst_i), .rst_ni(rst_dst_ni), .lc_en_i(lc_en),
        .lc_en_o(lc_en_passthrough));
    logic en_passthrough;
    assign en_passthrough = (lc_en_passthrough[0] == lc_multirail_pkg::On);

    always_ff @(posedge clk_dst_i or negedge rst_dst_ni) begin
        if (!rst_dst_ni) begin
            decoded_o     <= '0;
            direct_o      <= '0;
            passthrough_o <= '0;
        end else begin
            decoded_o     <= en_decoded ? data_i : '0;
            direct_o      <= lc_en;  // (b) raw bus capture
            passthrough_o <= en_passthrough ? data_i : '0;
        end
    end
endmodule
