// Two timer IRQs and two corresponding PLIC lanes at the decoded CSR boundary.
module timer_irq (
    input logic aon_clk, io_clk, plic_clk, aon_rst_n, io_rst_n, plic_rst_n,
    input logic reg_we, reg_error, unlocked, sleep,
    input logic [9:0] addr_hit,
    input logic [31:0] data,
    input logic [11:0] escalation,
    input logic [1:0] edge_mode, claim, complete,
    output logic [1:0] pending
);
    wire write = reg_we && !reg_error;
    wire [1:0] enabled, event_bits, state, update, irq, synced;
    wire set_state;

    // A free address hit and lock cannot bypass the shared write strobe.
    aon_timer_core timer (
        .clk_aon_i(aon_clk), .rst_aon_ni(aon_rst_n),
        .lc_escalate_en_i(escalation), .sleep_mode_i(sleep),
        .wkup_enable_o(enabled[0]), .wdog_enable_o(enabled[1]),
        .wkup_ctrl_reg_wr_i(write && addr_hit[0]), .wkup_ctrl_wr_data_i(data[12:0]),
        .wkup_thold_reg_wr_i(write && addr_hit[1]), .wkup_thold_wr_data_i(data),
        .wkup_count_reg_wr_i(write && addr_hit[2]), .wkup_count_wr_data_i(data),
        .wdog_ctrl_reg_wr_i(write && addr_hit[4] && unlocked), .wdog_ctrl_wr_data_i(data[1:0]),
        .wdog_bark_thold_reg_wr_i(write && addr_hit[5] && unlocked), .wdog_bark_thold_wr_data_i(data),
        .wdog_bite_thold_reg_wr_i(write && addr_hit[6] && unlocked), .wdog_bite_thold_wr_data_i(data),
        .wdog_count_reg_wr_i(write && addr_hit[7]), .wdog_count_wr_data_i(data),
        .wkup_intr_o(event_bits[0]), .wdog_intr_o(event_bits[1]), .wdog_reset_req_o(),
        .wkup_prescaler_o(), .wkup_thold_o(), .wkup_count_o(), .wdog_pause_o(),
        .wdog_bark_thold_o(), .wdog_bite_thold_o(), .wdog_count_o()
    );

    for (genvar i = 0; i < 2; i++) begin : states
        prim_subreg #(.DW(1), .SWACCESS("W1C"), .RESVAL(1'b0)) status (
            .clk_i(aon_clk), .rst_ni(aon_rst_n), .we(write && addr_hit[8]),
            .wd(data[i]), .de(set_state), .d(update[i]), .q(state[i]), .qs(), .qe()
        );
    end

    prim_intr_hw #(.Width(2)) intr (
        .clk_i(aon_clk), .rst_ni(aon_rst_n), .event_intr_i(event_bits),
        .reg2hw_intr_enable_q_i(2'b11), .reg2hw_intr_state_q_i(state),
        .reg2hw_intr_test_q_i(data[1:0]), .reg2hw_intr_test_qe_i(write && addr_hit[9]),
        .hw2reg_intr_state_de_o(set_state), .hw2reg_intr_state_d_o(update), .intr_o(irq)
    );
    prim_flop_2sync #(.Width(1)) u_sync_wkup_intr (
        .clk_i(io_clk), .rst_ni(io_rst_n), .d_i(irq[0]), .q_o(synced[0])
    );
    prim_flop_2sync #(.Width(1)) u_sync_wdog_intr (
        .clk_i(io_clk), .rst_ni(io_rst_n), .d_i(irq[1]), .q_o(synced[1])
    );
    rv_plic_gateway #(.N_SOURCE(2)) u_gateway (
        .clk_i(plic_clk), .rst_ni(plic_rst_n), .src_i(synced),
        .le_i(edge_mode), .claim_i(claim), .complete_i(complete), .ip_o(pending)
    );
endmodule
