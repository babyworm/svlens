// Copyright lowRISC contributors.
// SPDX-License-Identifier: Apache-2.0
// Small projections of ibex_icache.sv at ed044fc.
module top(
    input logic src_clk, dst_clk,
    input logic [3:0] data_i, busy_i, stale_i,
    input logic [1:0] pick_i, seed_i,
    output logic [1:0] way_q, count_q, seeded_q, half_q
);
    logic [3:0] data_q, busy_q, stale_q;
    logic [1:0] pick_q, seed_q;
    always_ff @(posedge src_clk) begin
        data_q <= data_i;
        busy_q <= busy_i;
        stale_q <= stale_i;
        pick_q <= pick_i;
        seed_q <= seed_i;
    end

    logic [1:0] way_d, count_d, seeded_d, half_d;
    always_comb begin
        way_d = '0;
        for (int i = 0; i < 2; i++)
            if (pick_q[i]) way_d |= data_q[2*i+:2];
    end
    always_comb begin
        count_d = '0;
        for (int i = 0; i < 4; i++)
            if (busy_q[i] & ~stale_q[i]) count_d += 2'b01;
    end
    always_comb begin
        seeded_d = seed_q;
        for (int i = 0; i < 2; i++)
            if (pick_q[i]) seeded_d |= data_q[2*i+:2];
    end
    always_comb begin
        half_d = '0;
        for (int i = 0; i < 2; i++)
            if (pick_q[0] == i[0]) half_d |= data_q[2*i+:2];
    end
    always_ff @(posedge dst_clk) begin
        way_q <= way_d;
        count_q <= count_d;
        seeded_q <= seeded_d;
        half_q <= half_d;
    end
endmodule
