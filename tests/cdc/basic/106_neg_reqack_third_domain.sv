// Test 106 (negative guard for 104): same recognized req/ack
// handshake, but the ack back into the primitive also ORs in a
// control flop from a THIRD clock domain (other_q on clk_other_i).
// The handshake protocol holds only the request domain's data
// stable, so traces from other_q into dst_fsm_cs/dst_ack_q are not
// answered by it and stay VIOLATIONs; the request-domain traces
// become INFO handshake as in 104.
//
// Expected: 2 violations, 2 cautions, 12 infos, 16 crossings.
//
// Base structure as in 104: req/ack downstream control tracing. Reduction of OpenTitan
// spi_host_command_cdc + prim_sync_reqack_data/prim_sync_reqack: the
// destination FSM (dst_fsm_cs) and ack flop (dst_ack_q) only ever see
// the synchronized request (dst_req via req_sync) and dst_ack_i, which
// the caller asserts only while that synchronized request is active
// ((core_ready | sw_rst_q) & core_cdc_req). core_ready combinationally
// reads the held command word, so the fan-in cone of dst_fsm_cs /
// dst_ack_q reaches back to every source-domain register that feeds
// the command latch -- but those values are held stable for the whole
// handshake (command_q latched before req, busy blocks re-latching),
// and the crossing itself is the recognized req/ack handshake.

module prim_flop_2sync #(parameter int Width = 1) (
    input  logic             clk_i,
    input  logic             rst_ni,
    input  logic [Width-1:0] d_i,
    output logic [Width-1:0] q_o
);
    logic [Width-1:0] sync_q;
    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) begin
            sync_q <= '0;
            q_o    <= '0;
        end else begin
            sync_q <= d_i;
            q_o    <= sync_q;
        end
    end
endmodule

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
    fsm_e src_fsm_ns, src_fsm_cs, dst_fsm_ns, dst_fsm_cs;
    logic src_req_d, src_req_q, src_ack;
    logic dst_ack_d, dst_ack_q, dst_req;
    logic src_handshake, dst_handshake;

    assign src_handshake = src_req_i & src_ack_o;
    assign dst_handshake = dst_req_o & dst_ack_i;

    prim_flop_2sync #(.Width(1)) req_sync (
        .clk_i(clk_dst_i), .rst_ni(rst_dst_ni), .d_i(src_req_q), .q_o(dst_req));
    prim_flop_2sync #(.Width(1)) ack_sync (
        .clk_i(clk_src_i), .rst_ni(rst_src_ni), .d_i(dst_ack_q), .q_o(src_ack));

    always_comb begin
        src_fsm_ns = src_fsm_cs;
        src_req_d  = src_req_q;
        src_ack_o  = 1'b0;
        unique case (src_fsm_cs)
            EVEN: begin
                src_req_d = src_req_i;
                src_ack_o = src_ack;
                if (src_handshake) src_fsm_ns = ODD;
            end
            ODD: begin
                src_req_d = ~src_req_i;
                src_ack_o = ~src_ack;
                if (src_handshake) src_fsm_ns = EVEN;
            end
            default: ;
        endcase
    end

    always_comb begin
        dst_fsm_ns = dst_fsm_cs;
        dst_req_o  = 1'b0;
        dst_ack_d  = dst_ack_q;
        unique case (dst_fsm_cs)
            EVEN: begin
                dst_req_o = dst_req;
                dst_ack_d = dst_ack_i;
                if (dst_handshake) dst_fsm_ns = ODD;
            end
            ODD: begin
                dst_req_o = ~dst_req;
                dst_ack_d = ~dst_ack_i;
                if (dst_handshake) dst_fsm_ns = EVEN;
            end
            default: ;
        endcase
    end

    always_ff @(posedge clk_src_i or negedge rst_src_ni) begin
        if (!rst_src_ni) begin
            src_fsm_cs <= EVEN;
            src_req_q  <= 1'b0;
        end else begin
            src_fsm_cs <= src_fsm_ns;
            src_req_q  <= src_req_d;
        end
    end

    always_ff @(posedge clk_dst_i or negedge rst_dst_ni) begin
        if (!rst_dst_ni) begin
            dst_fsm_cs <= EVEN;
            dst_ack_q  <= 1'b0;
        end else begin
            dst_fsm_cs <= dst_fsm_ns;
            dst_ack_q  <= dst_ack_d;
        end
    end
endmodule

module prim_sync_reqack_data #(
    parameter int unsigned Width       = 1,
    parameter bit          DataSrc2Dst = 1'b1,
    parameter bit          DataReg     = 1'b0,
    parameter bit          EnReqStabA  = 1
) (
    input  logic             clk_src_i,
    input  logic             rst_src_ni,
    input  logic             clk_dst_i,
    input  logic             rst_dst_ni,
    input  logic             src_req_i,
    output logic             src_ack_o,
    output logic             dst_req_o,
    input  logic             dst_ack_i,
    input  logic [Width-1:0] data_i,
    output logic [Width-1:0] data_o
);
    prim_sync_reqack u_prim_sync_reqack (.*);
    assign data_o = data_i;
endmodule

module neg_reqack_third_domain (
    input  logic       clk_i,
    input  logic       rst_ni,
    input  logic       clk_core_i,
    input  logic       rst_core_ni,
    input  logic [7:0] held_i,
    input  logic       valid_i,
    input  logic       sw_rst_i,
    input  logic       clk_other_i,
    input  logic       other_i,
    output logic       busy_o
);
    // Source domain: register bank + command latch. command_d feeds the
    // CDC data path; while a handshake is busy it selects command_q, so
    // the word the destination reads is held stable until the ack.
    logic [7:0] held_q, command_q, command_d;
    logic       valid_q, sw_rst_q, cdc_req_q, cdc_req_d, cdc_ack, command_ack;

    assign command_ack = valid_q & ~cdc_req_q & ~sw_rst_q;
    assign command_d   = command_ack ? held_q : command_q;
    assign cdc_req_d   = command_ack ? 1'b1 : cdc_ack ? 1'b0 : cdc_req_q;
    assign busy_o      = cdc_req_q;

    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) begin
            held_q    <= '0;
            command_q <= '0;
            valid_q   <= 1'b0;
            sw_rst_q  <= 1'b0;
            cdc_req_q <= 1'b0;
        end else begin
            held_q    <= held_i;
            command_q <= command_d;
            valid_q   <= valid_i;
            sw_rst_q  <= sw_rst_i;
            cdc_req_q <= cdc_req_d;
        end
    end

    // Destination domain: ready combinationally reads the held command
    // word (as spi_host_fsm does for csid/csaat); the ack back into the
    // primitive is gated by the synchronized request itself.
    logic       core_cdc_req, core_cdc_ack, core_ready;
    logic [7:0] core_command;
    logic       core_state_q, csid_q;

    assign core_ready   = ~core_state_q | (core_cdc_req & (core_command[0] == csid_q));
    logic other_q;
    always_ff @(posedge clk_other_i or negedge rst_ni) begin
        if (!rst_ni) other_q <= 1'b0;
        else         other_q <= other_i;
    end
    assign core_cdc_ack = (core_ready | sw_rst_q | other_q) & core_cdc_req;

    always_ff @(posedge clk_core_i or negedge rst_core_ni) begin
        if (!rst_core_ni) begin
            core_state_q <= 1'b0;
            csid_q       <= 1'b0;
        end else if (core_cdc_req) begin
            core_state_q <= ~core_state_q;
            csid_q       <= ~csid_q;
        end
    end

    prim_sync_reqack_data #(.Width(8), .DataSrc2Dst(1'b1)) u_sync_reqack (
        .clk_src_i  (clk_i),
        .rst_src_ni (rst_ni),
        .clk_dst_i  (clk_core_i),
        .rst_dst_ni (rst_core_ni),
        .src_req_i  (cdc_req_q),
        .src_ack_o  (cdc_ack),
        .dst_req_o  (core_cdc_req),
        .dst_ack_i  (core_cdc_ack),
        .data_i     (command_d),
        .data_o     (core_command)
    );
endmodule
