// Test 120 (guard for 117): only one leg of the differential pair
// reaches prim_diff_decode (the n input is tied idle) while the other
// leg is captured by a plain synchronizer. Without both legs in the
// same decoder there is no skew check on the pair, so neither leg is
// recognized and both keep the Ac_cdc04 wide-bus caution.
//
// Expected: 0 violations, 2 cautions (Ac_cdc04 two_ff), 0 infos,
//           2 crossings.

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

module prim_generic_flop #(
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

module prim_buf #(
    parameter int Width = 1
) (
    input  logic [Width-1:0] in_i,
    output logic [Width-1:0] out_o
);
    assign out_o = in_i;
endmodule

// Reduction of prim_diff_decode with AsyncOn=1: each leg of the
// differential pair gets its own prim_flop_2sync, and the decode FSM
// tolerates a one-cycle skew between the legs (the pair sampled
// inconsistently for one cycle after a level change) while a
// persistent inconsistent pair raises sigint_o.
module prim_diff_decode #(
    parameter bit AsyncOn = 1'b1
) (
    input  logic clk_i,
    input  logic rst_ni,
    input  logic diff_pi,
    input  logic diff_ni,
    output logic level_o,
    output logic sigint_o
);
    logic diff_pd, diff_nd, level_q, level_d;
    logic [1:0] state_q, state_d;
    if (AsyncOn) begin : gen_async
        prim_flop_2sync #(.Width(1), .ResetValue(1'b0)) i_sync_p (
            .clk_i, .rst_ni, .d_i(diff_pi), .q_o(diff_pd));
        prim_flop_2sync #(.Width(1), .ResetValue(1'b1)) i_sync_n (
            .clk_i, .rst_ni, .d_i(diff_ni), .q_o(diff_nd));
    end else begin : gen_no_async
        assign diff_pd = diff_pi;
        assign diff_nd = diff_ni;
    end
    always_comb begin
        state_d  = state_q;
        level_d  = level_q;
        sigint_o = 1'b0;
        if (diff_pd ^ diff_nd) begin
            state_d = 2'd0;
            level_d = diff_pd;
        end else if (state_q == 2'd0) begin
            state_d = 2'd1;  // one skewed cycle is legal
        end else begin
            sigint_o = 1'b1;
        end
    end
    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) begin
            state_q <= '0;
            level_q <= 1'b0;
        end else begin
            state_q <= state_d;
            level_q <= level_d;
        end
    end
    assign level_o = level_q;
endmodule

// Reduction of prim_alert_sender: the differential alert pair is
// registered in a hand-picked prim_generic_flop (reset 2'b10, the idle
// encoding) so synthesis cannot collapse the pair, and the ack pair
// coming back is decoded by prim_diff_decode.
module prim_alert_sender (
    input  logic clk_i,
    input  logic rst_ni,
    input  logic alert_req_i,
    input  logic ack_p_i,
    input  logic ack_n_i,
    output logic alert_p_o,
    output logic alert_n_o,
    output logic ack_level_o
);
    logic alert_pq, alert_nq, alert_pd, alert_nd;
    assign alert_pd = alert_req_i;
    assign alert_nd = ~alert_req_i;
    prim_generic_flop #(.Width(2), .ResetValue(2'b10)) u_prim_generic_flop (
        .clk_i, .rst_ni, .d_i({alert_nd, alert_pd}), .q_o({alert_nq, alert_pq}));
    assign alert_p_o = alert_pq;
    assign alert_n_o = alert_nq;

    logic ack_sigint;
    prim_diff_decode #(.AsyncOn(1'b1)) u_decode_ack (
        .clk_i, .rst_ni, .diff_pi(ack_p_i), .diff_ni(ack_n_i),
        .level_o(ack_level_o), .sigint_o(ack_sigint));
endmodule

// Reduction of prim_alert_receiver: the alert pair is buffered and
// decoded by prim_diff_decode, and the ack pair back to the sender is
// registered in a prim_generic_flop.
module prim_alert_receiver (
    input  logic clk_i,
    input  logic rst_ni,
    input  logic alert_p_i,
    input  logic alert_n_i,
    output logic alert_o,
    output logic ack_p_o,
    output logic ack_n_o
);
    logic alert_p, alert_n, alert_level, alert_sigint;
    prim_buf #(.Width(2)) u_prim_buf (
        .in_i({alert_n_i, alert_p_i}), .out_o({alert_n, alert_p}));
    prim_diff_decode #(.AsyncOn(1'b1)) u_decode_alert (
        .clk_i, .rst_ni, .diff_pi(alert_p), .diff_ni(alert_n),
        .level_o(alert_level), .sigint_o(alert_sigint));
    assign alert_o = alert_level | alert_sigint;

    logic ack_pq, ack_nq, ack_pd, ack_nd;
    assign ack_pd = alert_level;
    assign ack_nd = ~alert_level;
    prim_generic_flop #(.Width(2), .ResetValue(2'b10)) u_prim_generic_flop_ack (
        .clk_i, .rst_ni, .d_i({ack_nd, ack_pd}), .q_o({ack_nq, ack_pq}));
    assign ack_p_o = ack_pq;
    assign ack_n_o = ack_nq;
endmodule

module neg_alert_one_leg_decode (
    input  logic clk_src_i,
    input  logic rst_src_ni,
    input  logic clk_dst_i,
    input  logic rst_dst_ni,
    input  logic alert_req_i,
    output logic alert_o,
    output logic ack_level_o,
    output logic alert_n_synced_o
);
    logic alert_p, alert_n, ack_p, ack_n;
    prim_alert_sender u_alert_sender (
        .clk_i(clk_src_i), .rst_ni(rst_src_ni), .alert_req_i,
        .ack_p_i(1'b0), .ack_n_i(1'b1),
        .alert_p_o(alert_p), .alert_n_o(alert_n), .ack_level_o);
    // Only the p leg reaches the decoder; the n input is tied to its
    // idle value and the real n leg is captured elsewhere, so the
    // decoder never sees the pair it is supposed to skew-check.
    prim_alert_receiver u_alert_receiver (
        .clk_i(clk_dst_i), .rst_ni(rst_dst_ni),
        .alert_p_i(alert_p), .alert_n_i(1'b1),
        .alert_o, .ack_p_o(ack_p), .ack_n_o(ack_n));
    prim_flop_2sync #(.Width(1), .ResetValue(1'b1)) u_sync_n_plain (
        .clk_i(clk_dst_i), .rst_ni(rst_dst_ni),
        .d_i(alert_n), .q_o(alert_n_synced_o));
endmodule
