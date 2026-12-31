// Copyright lowRISC contributors.
// SPDX-License-Identifier: Apache-2.0
// Per-lane adaptations of OpenTitan register and parity updates.
module top(
    input logic src_clk, dst_clk, en_i,
    input logic [3:0] data_i,
    output logic [3:0] sat_q, prefix_q, sum_q,
    output logic [5:0] parity_q
);
    logic [3:0] data_q;
    logic en_q;
    always_ff @(posedge src_clk) begin
        data_q <= data_i;
        en_q <= en_i;
    end

    logic [3:0] sat_d, prefix_d, sum_d;
    logic [5:0] parity_d;
    always_comb begin
        sat_d = data_q;
        if (en_q && sat_d < '1) sat_d = sat_d + 1'b1;
    end
    always_comb begin
        prefix_d[0] = data_q[0];
        for (int i = 1; i < 4; i++)
            prefix_d[i] = prefix_d[i-1] | data_q[i];
    end
    always_comb begin
        sum_d = '0;
        for (int i = 0; i < 4; i++)
            sum_d = sum_d + data_q[i];
    end
    always_comb begin
        parity_d = {2'b0, data_q};
        parity_d[4] = ^(parity_d & 6'b000111);
        parity_d[5] = ^(parity_d & 6'b001110);
    end
    always_ff @(posedge dst_clk) begin
        sat_q <= sat_d;
        prefix_q <= prefix_d;
        sum_q <= sum_d;
        parity_q <= parity_d;
    end
endmodule
