// Other stalls, CSR operation validity and write data are independent inputs.
module ibex_cut (
    input logic clk_src, clk_i, rst_src_ni, rst_ni, source_d,
    input logic [74:0] instr_d,
    input logic [31:0] csr_wdata_int,
    input logic done_if_0, done_if_1, outstanding_memory_access, instr_valid_i,
    input logic instr_executing, flush_id, ready_wb_i, csr_wr, illegal_csr_insn_o,
    input logic other_stalls, multi_wait, ex_valid_i,
    output wire [17:0] mie_q,
    output wire [31:0] mscratch_q, dscratch0_q
);
    logic sender_q;
    logic [74:0] instr_q;
    always_ff @(posedge clk_src or negedge rst_src_ni)
        if (!rst_src_ni) sender_q <= 0;
        else sender_q <= source_d;
    always_ff @(posedge clk_i or negedge rst_ni)
        if (!rst_ni) instr_q <= '0;
        else instr_q <= instr_d;

    // A source change can produce either value at the LSU boundary.
    wire lsu_req_done_i = sender_q ? done_if_1 : done_if_0;
    wire csr_access_o, ld;
    decoder u_decoder (
        .access(csr_access_o), .load(ld), .mul(), .divi(), .controls(instr_q)
    );
    wire lsu_req_dec = ld;
    wire stall_mem = instr_valid_i &
        (outstanding_memory_access | (lsu_req_dec & ~lsu_req_done_i));
    wire multicycle_done = lsu_req_dec ? ~stall_mem : ex_valid_i;
    wire stall_id = other_stalls | stall_mem | (multi_wait & ~(multicycle_done & ready_wb_i));
    wire instr_done = ~stall_id & ~flush_id & instr_executing;
    wire instr_id_done_o = instr_done & ready_wb_i;
    wire csr_op_en_o = csr_access_o & instr_executing & instr_id_done_o;
    wire csr_we_int = csr_wr & csr_op_en_o & ~illegal_csr_insn_o;
    wire [11:0] csr_addr_i = instr_q[32:21];
    wire [17:0] mie_d = {csr_wdata_int[3], csr_wdata_int[7], csr_wdata_int[11], csr_wdata_int[30:16]};

    ibex_csr #(.Width(18)) u_mie_csr (
        .clk_i(clk_i), .rst_ni(rst_ni), .wr_data_i(mie_d),
        .wr_en_i(csr_we_int && csr_addr_i == 12'h304), .rd_data_o(mie_q), .rd_error_o()
    );
    ibex_csr u_mscratch_csr (
        .clk_i(clk_i), .rst_ni(rst_ni), .wr_data_i(csr_wdata_int),
        .wr_en_i(csr_we_int && csr_addr_i == 12'h340), .rd_data_o(mscratch_q), .rd_error_o()
    );
    ibex_csr u_dscratch0_csr (
        .clk_i(clk_i), .rst_ni(rst_ni), .wr_data_i(csr_wdata_int),
        .wr_en_i(csr_we_int && csr_addr_i == 12'h7b2), .rd_data_o(dscratch0_q), .rd_error_o()
    );
endmodule
