module se0_miter (
    input logic [`SHARED_W-1:0] shared,
    input logic pinflip_a,
    input logic pinflip_b,
    output wire diff_value,
    output wire diff_vector,
    output wire diff_any,
    output wire diff_dp,
    output wire split_both
);
    wire val_a, val_b;
    wire [5:0] vec_a, vec_b;
    wire dp_a, dp_b;

    se0_cone cone_a (
        .shared(shared),
        .pinflip(pinflip_a),
        .stored_value_d(val_a),
        .stored_vector_d(vec_a),
        .usb_dp(dp_a)
    );
    se0_cone cone_b (
        .shared(shared),
        .pinflip(pinflip_b),
        .stored_value_d(val_b),
        .stored_vector_d(vec_b),
        .usb_dp(dp_b)
    );

    // Keep both coherent samples as references for the same pre-edge state.
    wire val_split;
    wire [5:0] vec_split;
    se0_split cone_split (
        .shared(shared),
        .pinflip(pinflip_a),
        .pinflip_dn(pinflip_b),
        .stored_value_d(val_split),
        .stored_vector_d(vec_split),
        .usb_dp()
    );

    assign diff_value = val_a != val_b;
    assign diff_vector = vec_a != vec_b;
    assign diff_any = diff_value | diff_vector;
    assign diff_dp = dp_a != dp_b;
    assign split_both = (val_split != val_a) && (val_split != val_b) &&
                        (vec_split != vec_a) && (vec_split != vec_b);
endmodule
