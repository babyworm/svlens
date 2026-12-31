// Expose the original intermediate-register binding as independent bits.
module producer(input wire [67:0] bus, output wire [33:0] imd_val_q_ex_o [2]);
    assign imd_val_q_ex_o[0] = bus[67:34];
    assign imd_val_q_ex_o[1] = bus[33:0];
endmodule

module top(input wire clk_i, rst_ni, input wire [67:0] bus, output wire [31:0] result);
    import ibex_pkg::*;
    wire [33:0] imd_val_q_ex [2];
    producer id_stage_i(bus, imd_val_q_ex);
    ibex_ex_block #(
        .RV32M(RV32MSingleCycle), .RV32B(RV32BNone), .BranchTargetALU(1)
    ) ex_block_i (
        .clk_i, .rst_ni, .imd_val_q_i(imd_val_q_ex),
        .alu_operator_i(ALU_ADD), .alu_operand_a_i('0), .alu_operand_b_i('0),
        .alu_instr_first_cycle_i(1'b1), .bt_a_operand_i('0), .bt_b_operand_i('0),
        .multdiv_operator_i(md_op_e'(0)), .mult_en_i('0), .div_en_i('0),
        .mult_sel_i('0), .div_sel_i('0), .multdiv_signed_mode_i('0),
        .multdiv_operand_a_i('0), .multdiv_operand_b_i('0), .multdiv_ready_id_i('0),
        .data_ind_timing_i('0), .imd_val_we_o(), .imd_val_d_o(), .alu_adder_result_ex_o(),
        .result_ex_o(result), .branch_target_o(), .branch_decision_o(), .ex_valid_o()
    );
endmodule
