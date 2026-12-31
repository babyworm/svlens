// Each request stores a 32-bit payload starting at local offset 22.
module compare(
    input wire [211:0] packet,
    input wire [1:0] req_wptr, req_rptr, adapter_wptr, adapter_rptr, fsm,
    input wire req_reset, adapter_reset,
    input wire [31:0] ctrl,
    input wire [3:0] enable_q,
    input wire [`OTHER-1:0] other,
    input wire [63:0] replacement,
    input wire flip,
    output wire changed
);
    wire [63:0] lhs, rhs;
    wire [211:0] alternate = {packet[211:160], replacement[63:32],
                              packet[127:54], replacement[31:0], packet[21:0]};
    cut a(.result(lhs), .*);
    // A separate state toggle is a positive control for the comparison.
    cut b(.result(rhs), .packet(flip ? packet : alternate), .fsm(fsm ^ {1'b0, flip}), .*);
    assign changed = lhs != rhs;
endmodule
