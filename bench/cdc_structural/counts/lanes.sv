// The status checks inspect different halves of a packed request vector.
module top(input logic clk_a, clk_b, input logic [3:0] din,
           output logic single_req, no_conflict, both_set, any_set, zeros, pair, blocked, total);
    logic [1:0] lo_q, hi_q;
    always_ff @(posedge clk_a) begin
        lo_q <= din[1:0];
        hi_q <= din[3:2];
    end

    wire [3:0] req = {hi_q, lo_q};
    always_ff @(posedge clk_b) begin
        single_req <= $onehot(req & 4'b0011);
        no_conflict <= $onehot0(req & 4'b1100);
        both_set <= $countones(req & 4'b0011) == 2;
        any_set <= $countones(req & 4'b1100) != 0;
        zeros <= $countbits(req | 4'b1100, 1'b0) == 1;
        pair <= $countbits(req & 4'b1100, 1'b1) == 2;
        blocked <= $onehot({2'b11, req});
        total <= $countones(req) == 2;
    end
endmodule
