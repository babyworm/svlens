// Two independent pre-edge valuations. Only the three KMAC interface
// state bits are tied in the shared-state experiment.
module cross_state (
    input logic [`WIDTH-1:0] a, b,
    input logic [3:0] invalid_a, invalid_b,
    input logic split,
    output wire valid_a, ack_b, both,
    output wire [2:0] state_a, state_b
);
    logic [`WIDTH-1:0] pre_b;
    wire done_b, invalid_o_b;

    assign state_a = {a[`S2], a[`S1], a[`S0]};
    assign state_b = split ? {b[`S2], b[`S1], b[`S0]} : state_a;
    always_comb begin
        pre_b = b;
        {pre_b[`S2], pre_b[`S1], pre_b[`S0]} = state_b;
    end

    kmac_if kmac_a (.shared(a), .invalid_in(invalid_a), .valid(valid_a));
    kmac_if kmac_b (
        .shared(pre_b),
        .invalid_in(invalid_b),
        .done(done_b),
        .invalid_o(invalid_o_b)
    );
    ctrl ctrl_b (
        .shared(pre_b),
        .kmac_done(done_b),
        .kmac_invalid(invalid_o_b),
        .op_ack(ack_b)
    );

    assign both = valid_a && ack_b;
endmodule
