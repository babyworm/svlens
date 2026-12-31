module pc_capture(
    input clk, cpu_tick, sys_tick, arm, dump_event, redirect, ready,
    input [31:0] take_new,
    output [31:0] pc, sampled, stored,
    output en, capture, fetched
);
    wire [127:0] dump, sample, slots;
    wire [30:0] d;
    wire valid;
    // Feed the address FF back into its RTL D cone. All stimuli here
    // are local to the cache, not a program or an instruction-bus model.
    pc_ff sender(
        .q(dump[95:65]), .branch_i(redirect), .addr_i(32'd252), .ready_i(ready),
        .data_valid(1'b1), .skid_valid_q(1'b0), .skid_data_q(16'b0), .skid_err_q(1'b0),
        .output_data(32'h0000_0013), .output_err(1'b0), .valid_o(valid), .addr_o(pc), .d
    );
    assign fetched = cpu_tick && !redirect && ready && valid;

    // The receiver equation was checked for all other slot values.
    timing receiver(
        .clk, .cpu_tick, .sys_tick, .arm, .dump_event, .unlocked(1'b1),
        .next_dump({32'd0, d, 65'd0}), .take_new({32'd0, take_new, 64'd0}),
        .source_q(dump), .slots, .en, .capture, .sampled(sample)
    );
    assign sampled = sample[95:64];
    assign stored = slots[95:64];
endmodule
