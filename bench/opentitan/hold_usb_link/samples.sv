// The first destination edge coincides with one USB edge. Then the
// source stays at the new value for two more destination edges.
module samples (
    input wire clk,
    input wire [2:0] link_q, take_new,
    input wire [1:0] detector_q,
    input wire [`FREE_BITS-1:0] free_bits,
    output wire [5:0] link_edge,
    output reg [5:0] pair_q,
    output reg [2:0] status1_q, status2_q,
    output wire [8:0] observed,
    output wire consistent, caught_up
);
    graph source (.*);
    wire [2:0] sample = (link_q & ~take_new) | (link_edge[2:0] & take_new);
    reg seen = 1'b0;
    always @(posedge clk) begin
        seen <= 1;
        if (!seen) pair_q <= link_edge;
        // The extracted 13:11 lane checks establish both buffer aliases.
        status1_q <= seen ? pair_q[2:0] : sample;
        status2_q <= status1_q;
    end
    assign observed = {pair_q, status2_q};
    wire [2:0] old_code = pair_q[5:3];
    wire [2:0] new_code = pair_q[2:0];
    assign consistent = ((status2_q ^ old_code) & (status2_q ^ new_code)) == 0;
    assign caught_up = status2_q == new_code;
endmodule
