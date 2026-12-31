// The second copy sees the first copy's state and a new sleep request.
module miter (
    input wire rst_n, low_power, previous_sleep,
    input wire [141:0] prior, live, mode,
    input wire [70:0] enable,
    output wire [141:0] awake, again,
    output wire sleep_d, changed, all_changed, high_z
);
    wire [141:0] d, ad, next_d;
    bank first (.*);
    assign awake = rst_n ? d : ad;
    bank second (.low_power(1'b1), .previous_sleep(sleep_d), .prior(awake),
                 .d(next_d), .ad(), .sleep_d(), .*);
    assign again = rst_n ? next_d : ad;
    assign changed = |(prior ^ awake);
    assign all_changed = &(awake ^ again);
    assign high_z = mode == {71{2'b10}};
endmodule
