// The external wires depend on the final value of the accumulator.
module top(
    input logic src_clk, dst_clk, data_i, pick_i, seed_i,
    output logic init_loop_q, rhs_loop_q, guard_loop_q, self_loop_q, late_loop_q
);
    logic data_q, pick_q, seed_q;
    always_ff @(posedge src_clk) begin
        data_q <= data_i;
        pick_q <= pick_i;
        seed_q <= seed_i;
    end
    logic init_loop_d, rhs_loop_d, guard_loop_d, self_loop_d, late_loop_d;
    wire init = init_loop_d ^ seed_q;
    always_comb begin
        init_loop_d = init;
        if (pick_q) init_loop_d |= data_q;
    end
    wire contribution = rhs_loop_d ^ data_q;
    always_comb begin
        rhs_loop_d = seed_q;
        if (pick_q) rhs_loop_d |= contribution;
    end
    wire enable = guard_loop_d ^ pick_q;
    always_comb begin
        guard_loop_d = seed_q;
        if (enable) guard_loop_d |= data_q;
    end
    always_comb self_loop_d = self_loop_d ^ data_q;
    always_comb begin
        if (pick_q) late_loop_d = late_loop_d ^ data_q;
        else late_loop_d = seed_q;
    end
    always_ff @(posedge dst_clk) begin
        init_loop_q <= init_loop_d;
        rhs_loop_q <= rhs_loop_d;
        guard_loop_q <= guard_loop_d;
        self_loop_q <= self_loop_d;
        late_loop_q <= late_loop_d;
    end
endmodule
