// Test 113 (negative pair, FP pattern 4): a level interrupt wired
// straight into the core WITHOUT a synchronizer, mirroring
// top_earlgrey's rv_timer -> ibex irq_timer_i path (the timer
// interrupt bypasses the PLIC; it also appears in the PLIC source
// vector, fixture 112's shape).  ibex_cs_registers assigns
// mip.irq_timer = irq_timer_i combinationally and the resulting
// irq_pending combinationally steers fetch, core-busy and writeback,
// so the asynchronous level fans out into every capture flop in that
// control cone (406 dests in top_earlgrey: ibex, flash, xbar, RAM,
// ROM).  The level is held until software services the timer, but
// no synchronizer, handshake or FIFO exists on the path, so the
// held-level protocol alone does not clear the crossings: each
// capture flop stays VIOLATION.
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

module neg_intr_direct_core_capture (
    input  logic        clk_src_i,
    input  logic        rst_src_ni,
    input  logic        clk_dst_i,
    input  logic        rst_dst_ni,
    input  logic        state_q_i,
    input  logic        enable_q_i,
    input  logic        mie_i,
    input  logic [31:0] rf_wdata_i,
    output logic        instr_valid_id_o,
    output logic        core_busy_o,
    output logic [31:0] rf_reg_o
);
    logic intr_timer;
    prim_intr_hw u_intr_hw (
        .clk_i(clk_src_i), .rst_ni(rst_src_ni),
        .state_q_i, .enable_q_i, .intr_o(intr_timer));

    // mip.irq_timer = irq_timer_i, irq_pending combinational.
    logic irq_pending;
    assign irq_pending = intr_timer & mie_i;

    logic        instr_valid_id_q;
    logic        core_busy_q;
    logic [31:0] rf_reg_q;
    always_ff @(posedge clk_dst_i or negedge rst_dst_ni) begin
        if (!rst_dst_ni) begin
            instr_valid_id_q <= 1'b0;
            core_busy_q      <= 1'b0;
            rf_reg_q         <= '0;
        end else begin
            instr_valid_id_q <= ~irq_pending;
            core_busy_q      <= irq_pending | instr_valid_id_q;
            rf_reg_q         <= irq_pending ? 32'h0 : rf_wdata_i;
        end
    end
    assign instr_valid_id_o = instr_valid_id_q;
    assign core_busy_o      = core_busy_q;
    assign rf_reg_o         = rf_reg_q;
endmodule
