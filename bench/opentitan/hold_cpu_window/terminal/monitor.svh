// Observe the effect of the previous IO/4 sample, before the next update.
// The slot is under the external reset and can outlive the CPU reset.
logic terminal = 0, taken = 0;
logic [31:0] sampled;
always_ff @(posedge clk_i) begin
    terminal <= dump_capture && !low_power;
    taken <= capture;
    sampled <= incoming;
end
assign bad = (capture != (dump_capture && armed)) || (terminal && sys_src) ||
             (taken && rst_ni && stored != sampled);
