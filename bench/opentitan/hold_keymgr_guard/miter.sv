module miter (
    input logic [`WIDTH-1:0] shared,
    input logic [3:0] invalid_in_a,
    input logic [3:0] invalid_in_b,
    input logic early_done,
    output wire valid_a,
    output wire valid_b,
    output wire done_a,
    output wire done_b,
    output wire op_ack_a,
    output wire op_ack_b,
    output wire [3:0] invalid_d_a,
    output wire [3:0] invalid_d_b,
    output wire next_state_a,
    output wire next_state_b,
    output wire data_valid_a,
    output wire data_valid_b,
    output wire err_invalid_a,
    output wire err_invalid_b,
    output wire stable,
    output wire invalid_d_diff,
    output wire diff_next,
    output wire diff_data,
    output wire diff_err,
    output wire overlap
);
    wire invalid_o_a, invalid_o_b;

    kmac_if kmac_a (
        .shared(shared),
        .invalid_in(invalid_in_a),
        .valid(valid_a),
        .done(done_a),
        .invalid_d(invalid_d_a),
        .invalid_o(invalid_o_a)
    );
    kmac_if kmac_b (
        .shared(shared),
        .invalid_in(invalid_in_b),
        .valid(valid_b),
        .done(done_b),
        .invalid_d(invalid_d_b),
        .invalid_o(invalid_o_b)
    );

    ctrl ctrl_a (
        .shared(shared),
        .kmac_done(done_a | early_done),
        .kmac_invalid(invalid_o_a),
        .next_state(next_state_a),
        .data_valid(data_valid_a),
        .err_invalid(err_invalid_a),
        .op_ack(op_ack_a)
    );
    ctrl ctrl_b (
        .shared(shared),
        .kmac_done(done_b | early_done),
        .kmac_invalid(invalid_o_b),
        .next_state(next_state_b),
        .data_valid(data_valid_b),
        .err_invalid(err_invalid_b),
        .op_ack(op_ack_b)
    );

    assign diff_next = next_state_a != next_state_b;
    assign diff_data = data_valid_a != data_valid_b;
    assign diff_err = err_invalid_a != err_invalid_b;
    assign stable = !(diff_next || diff_data || diff_err);
    assign invalid_d_diff = invalid_d_a != invalid_d_b;
    assign overlap = early_done && (diff_next || diff_data || diff_err);
endmodule
