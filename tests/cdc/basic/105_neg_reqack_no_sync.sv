// Test 105 (negative pair for 104): a module merely NAMED
// prim_sync_reqack, but with no synchronizer inside -- dst_req is the
// raw source request and the destination FSM/ack flops sample an
// asynchronous control signal directly. The name alone must not turn
// these into INFO handshake: without a recognized req/ack handshake
// crossing pair inside the instance, every trace stays a VIOLATION.
//
// Expected: 4 violations, 0 cautions, 0 infos, 4 crossings.

module prim_sync_reqack (
    input  logic clk_src_i,
    input  logic rst_src_ni,
    input  logic clk_dst_i,
    input  logic rst_dst_ni,
    input  logic src_req_i,
    output logic src_ack_o,
    output logic dst_req_o,
    input  logic dst_ack_i
);
    typedef enum logic {EVEN, ODD} fsm_e;
    fsm_e dst_fsm_ns, dst_fsm_cs;
    logic src_req_q, dst_ack_q;

    // No req_sync/ack_sync: the request crosses combinationally.
    assign dst_req_o = src_req_q;
    assign src_ack_o = dst_ack_q;

    always_comb begin
        dst_fsm_ns = dst_fsm_cs;
        if (dst_req_o & dst_ack_i)
            dst_fsm_ns = (dst_fsm_cs == EVEN) ? ODD : EVEN;
    end

    always_ff @(posedge clk_src_i or negedge rst_src_ni) begin
        if (!rst_src_ni) src_req_q <= 1'b0;
        else             src_req_q <= src_req_i;
    end

    always_ff @(posedge clk_dst_i or negedge rst_dst_ni) begin
        if (!rst_dst_ni) begin
            dst_fsm_cs <= EVEN;
            dst_ack_q  <= 1'b0;
        end else begin
            dst_fsm_cs <= dst_fsm_ns;
            dst_ack_q  <= dst_ack_i;
        end
    end
endmodule

module neg_reqack_no_sync (
    input  logic clk_i,
    input  logic rst_ni,
    input  logic clk_core_i,
    input  logic rst_core_ni,
    input  logic req_i,
    input  logic ctrl_i,
    output logic ack_o
);
    // Asynchronous control from the source domain, gated only by the
    // unsynchronized request: dst_fsm_cs/dst_ack_q sample it directly.
    logic ctrl_q, cdc_req_q, core_cdc_req, core_cdc_ack;

    assign core_cdc_ack = ctrl_q & core_cdc_req;

    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) begin
            ctrl_q    <= 1'b0;
            cdc_req_q <= 1'b0;
        end else begin
            ctrl_q    <= ctrl_i;
            cdc_req_q <= req_i;
        end
    end

    prim_sync_reqack u_prim_sync_reqack (
        .clk_src_i  (clk_i),
        .rst_src_ni (rst_ni),
        .clk_dst_i  (clk_core_i),
        .rst_dst_ni (rst_core_ni),
        .src_req_i  (cdc_req_q),
        .src_ack_o  (ack_o),
        .dst_req_o  (core_cdc_req),
        .dst_ack_i  (core_cdc_ack)
    );
endmodule
