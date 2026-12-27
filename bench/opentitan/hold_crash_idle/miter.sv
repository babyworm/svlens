module miter(
    input dump_event, unlocked, cfg, sleeping,
    input [127:0] dump, slots,
    input [4:0] fsm, wakeups_i,
    input rst_reg_we, rst_reg_error, pwr_reg_we, pwr_reg_error,
    input [5:0] rst_reg_addr, pwr_reg_addr,
    input [31:0] rst_reg_wdata, pwr_reg_wdata,
    input abort_i, wr_i, record_dis_i,
    input [6:0] data_i, info,
    input en, hint, record, previous, low_power,
    output capture, start, fall, entry, sw_hint, en_d, hint_d, record_d, previous_d,
    output [127:0] slots_d,
    output [6:0] info_d,
    output changed, fall_error
);
    bank dut(.*);
    assign changed = slots != slots_d;
    // FastPwrStateFallThrough from pwrmgr_pkg.sv in the pinned file list.
    assign fall_error = fall != (fsm == 5'd10);
endmodule
