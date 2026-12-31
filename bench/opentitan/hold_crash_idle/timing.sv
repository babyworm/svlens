module timing(
    input clk, cpu_tick, sys_tick, arm, dump_event, unlocked,
    input [127:0] next_dump, take_new,
    output reg [127:0] source_q, slots,
    output reg en,
    output capture,
    output [127:0] sampled,
    output consistent
);
    // A free local data interface. The alignment bit has no source FF.
    wire [127:0] source_d = {next_dump[127:65], 1'b0, next_dump[63:0]};
    assign sampled = cpu_tick ? (source_q & ~take_new) | (source_d & take_new) : source_q;
    wire [127:0] slots_d;
    wire en_d;
    bank dut(
        .rst_reg_we(arm), .rst_reg_error(1'b0), .rst_reg_addr(6'h18),
        .rst_reg_wdata(32'd1), .unlocked, .dump_event, .dump(sampled),
        .slots, .en, .en_d, .capture, .slots_d,
        // The independent wake recorder has no route to this receiver.
        .cfg(1'b0), .sleeping(1'b0), .fsm(5'd0), .wakeups_i(5'd0),
        .pwr_reg_we(1'b0), .pwr_reg_error(1'b0), .pwr_reg_addr(6'd0), .pwr_reg_wdata(32'd0),
        .abort_i(1'b0), .wr_i(1'b0), .record_dis_i(1'b0), .data_i(7'd0),
        .hint(1'b0), .record(1'b0), .info(7'd0), .previous(1'b0), .low_power(1'b0)
    );

    // A model step can advance either clock, neither or both.
    always @(posedge clk) begin
        if (cpu_tick) source_q <= source_d;
        if (sys_tick) begin
            en <= en_d;
            slots <= slots_d;
        end
    end
    assign consistent = (slots == source_q);
endmodule
