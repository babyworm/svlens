// Test 112 (negative pair, FP pattern 4): a level interrupt output
// captured by the PLIC gateway WITHOUT a synchronizer, mirroring
// top_earlgrey's rv_plic_gateway: prim_intr_hw flops intr_o in the
// source domain (intr_o <= intr_state_q & intr_enable_q, held until
// software clears the state) and the gateway in the destination
// domain samples src_i with a single flop (src_q, edge-detect
// history) while the combinational set logic
// (set = le ? src_i & ~src_q : src_i) feeds the ip_o and ia flops in
// the same cycle.  There is no 2-FF synchronizer anywhere on the
// path -- src_q is not a first sync stage for ip_o/ia, it is a
// parallel capture -- so the held-level protocol alone does not
// clear the crossings: all three capture flops stay VIOLATION
// (114 sources x 3 dests = 342 of top_earlgrey's 748 intr_o
// VIOLATIONs; the rest is fixture 113's direct-to-core shape).
//
// Expected: 3 violations, 0 cautions, 0 infos, 3 crossings.

module prim_intr_hw (
    input  logic clk_i,
    input  logic rst_ni,
    input  logic state_q_i,
    input  logic enable_q_i,
    output logic intr_o
);
    if (1) begin : gen_flop_intr_output
        always_ff @(posedge clk_i or negedge rst_ni) begin
            if (!rst_ni) intr_o <= 1'b0;
            else         intr_o <= state_q_i & enable_q_i;
        end
    end
endmodule

module rv_plic_gateway #(
    parameter int N_SOURCE = 1
) (
    input  logic                clk_i,
    input  logic                rst_ni,
    input  logic [N_SOURCE-1:0] src_i,
    input  logic [N_SOURCE-1:0] le_i,
    input  logic [N_SOURCE-1:0] claim_i,
    input  logic [N_SOURCE-1:0] complete_i,
    output logic [N_SOURCE-1:0] ip_o
);
    logic [N_SOURCE-1:0] ia;    // interrupt active
    logic [N_SOURCE-1:0] set;
    logic [N_SOURCE-1:0] src_q;

    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) src_q <= '0;
        else         src_q <= src_i;
    end

    always_comb begin
        for (int i = 0; i < N_SOURCE; i++) begin
            set[i] = (le_i[i]) ? src_i[i] & ~src_q[i] : src_i[i];
        end
    end

    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) ip_o <= '0;
        else         ip_o <= (ip_o | (set & ~ia & ~ip_o)) & (~(ip_o & claim_i));
    end

    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) ia <= '0;
        else         ia <= (ia | (set & ~ia)) & (~(ia & complete_i & ~ip_o));
    end
endmodule

module neg_intr_plic_gateway_capture (
    input  logic clk_src_i,
    input  logic rst_src_ni,
    input  logic clk_dst_i,
    input  logic rst_dst_ni,
    input  logic state_q_i,
    input  logic enable_q_i,
    input  logic le_i,
    input  logic claim_i,
    input  logic complete_i,
    output logic ip_o
);
    logic intr;
    prim_intr_hw u_intr_hw (
        .clk_i(clk_src_i), .rst_ni(rst_src_ni),
        .state_q_i, .enable_q_i, .intr_o(intr));

    rv_plic_gateway u_gateway (
        .clk_i(clk_dst_i), .rst_ni(rst_dst_ni),
        .src_i(intr), .le_i, .claim_i, .complete_i, .ip_o);
endmodule
