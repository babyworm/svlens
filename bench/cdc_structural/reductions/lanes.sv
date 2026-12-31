// Each unpacked element holds one bit from each launch FF.
module top(input logic clk_a, clk_b, input logic [3:0] din,
           output logic lo_any, hi_any, lo_all, hi_all, lo_odd, hi_odd, blocked, both);
    logic [1:0] lo_q, hi_q;
    always_ff @(posedge clk_a) begin
        lo_q <= din[1:0];
        hi_q <= din[3:2];
    end

    wire [1:0] lanes [1:0];
    assign lanes[0] = {hi_q[0], lo_q[0]};
    assign lanes[1] = {hi_q[1], lo_q[1]};
    wire signed [1:0] ascending [4:5];
    assign ascending[4] = lanes[0];
    assign ascending[5] = lanes[1];
    wire enabled [0:2];
    assign enabled[0] = lo_q[0];
    assign enabled[1] = hi_q[0];
    assign enabled[2] = 1'b0;

    always_ff @(posedge clk_b) begin
        lo_any <= |(lanes.or() & 2'b01);
        hi_any <= |(lanes.or() & 2'b10);
        lo_all <= |(ascending.and() & 2'b01);
        hi_all <= |(ascending.and() & 2'b10);
        lo_odd <= |(lanes.xor() & 2'b01);
        hi_odd <= |(lanes.xor() & 2'b10);
        blocked <= enabled.and();
        both <= |ascending.or();
    end
endmodule
