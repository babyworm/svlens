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
    output changed, lane_error, fall_error, cpu_we, cpu_error, hint_we, hint_error, record_error
);
    bank dut(.*);
    assign changed = slots != slots_d;
    // Prove the entire transfer function with independent dump and slot bits.
    assign lane_error = (capture != (en && dump_event)) ||
                        (slots_d != (capture ? dump : slots));
    // Starting from EN=0, a simultaneous dump cannot mask a software write of one.
    wire cpu_write = rst_reg_we && !rst_reg_error && rst_reg_addr == 6'h18;
    assign cpu_error = (cpu_we != cpu_write) ||
                       (en_d != (cpu_write && unlocked && rst_reg_wdata[0]));
    wire hint_write = pwr_reg_we && !pwr_reg_error && pwr_reg_addr == 6'h10;
    assign hint_error = (hint_we != hint_write) ||
                        (hint_d != (hint_write && cfg && pwr_reg_wdata[0]));
    wire rising = low_power && !previous;
    assign record_error = (previous_d != low_power) || (start != rising) ||
                          (record_d != (rising && !record_dis_i));
    // FastPwrStateFallThrough from pwrmgr_pkg.sv in the pinned file list.
    assign fall_error = fall != (fsm == 5'd10);
endmodule
