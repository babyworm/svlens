// One loop iteration updates one endpoint. CROSS couples only the ready input.
module top #(parameter int SLOT = 0, CROSS = 0, GUARD = 0) (
    input logic src_clk, dst_clk, a_i, b_i, c_i, d_i,
    output logic first_q
);
    logic a_q, b_q, c_q, d_q;
    always_ff @(posedge src_clk) begin
        a_q <= a_i;
        b_q <= b_i;
        c_q <= c_i;
        d_q <= d_i;
    end

    typedef struct packed {logic ready, pending;} source_t;
    typedef struct packed {logic pending;} target_t;
    source_t [1:0] status;
    target_t [1:0] next_state;
    assign status[0] = {a_q, b_q};
    assign status[1] = {c_q, d_q};

    always_comb begin
        for (int i = 0; i < 2; i++) begin
            next_state[i].pending = status[i ^ CROSS].ready | status[i].pending;
        end
    end

    logic enable, payload;
    if (GUARD == 1) begin : gated
        assign enable = next_state[SLOT].pending;
        assign payload = 1'b1;
    end else begin : direct
        assign enable = 1'b1;
        assign payload = next_state[SLOT].pending;
    end

    always_ff @(posedge dst_clk)
        if (enable) first_q <= payload;
endmodule
