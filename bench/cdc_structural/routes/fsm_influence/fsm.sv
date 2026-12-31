// Free FF snapshots isolate one transition of a four-state serial controller.
module top (
    input logic dst_clk, src_clk,
    input logic [1:0] state_i, lead_i, trail_i,
    input logic enable_i, override_i, stall_i,
    output logic event_q
);
    localparam logic [1:0] Idle = 0, WaitLead = 1, High = 2, WaitTrail = 3;
    logic [1:0] state_q, state_d, lead_q, trail_q;
    logic enable_q, override_q, stall_q;

    always_ff @(posedge dst_clk) lead_q <= lead_i;
    always_ff @(posedge dst_clk) trail_q <= trail_i;
    always_ff @(posedge dst_clk) begin
        state_q <= state_i;
        enable_q <= enable_i;
        override_q <= override_i;
        stall_q <= stall_i;
    end

    always_comb begin
        state_d = state_q;
        if (override_q)
            state_d = Idle;
        else if (enable_q) begin
            case (state_q)
                WaitLead: if (lead_q == 0) state_d = High;
                High: state_d = WaitTrail;
                WaitTrail: if (trail_q == 0) state_d = Idle;
                default: state_d = WaitLead;
            endcase
        end
    end

    wire changed = state_d != state_q;
    wire pulse = !override_q && changed && (state_d == WaitLead);
    wire event_d = (changed && !stall_q) ? pulse : 1'b0;
    always_ff @(posedge dst_clk) event_q <= event_d;
endmodule
