// One passing partition clock edge per step, with reset inactive.
module window (
    input wire step,
    input wire [`FREE_BITS-1:0] free_bits,
    output reg [11:0] state_raw_q,
    output reg [7:0] gate_q,
    output wire [11:0] state_d,
    output wire [7:0] gate_next,
    output wire update, gate_changed, data_changed, buffer_reg_en, past_init, next_past_init
);
    reg [239:0] ecc_q;
    reg [4:0] counter_q;
    wire [239:0] ecc_d;
    wire [4:0] counter_d;
    reg [1919:0] data_q;
    wire [1919:0] data_next;
    miter edge_check (.rst_ni(1'b1), .state_changed(), .*);
    // The complement of ResetSt and the four initialization states is
    // closed under the extracted transition relation, even for unused codes.
    function automatic logic outside_init(input logic [11:0] state);
        case (state)
            12'b001001101010, 12'b110100100111, 12'b001110110001,
            12'b110010000100, 12'b101000011100: outside_init = 1'b0;
            default: outside_init = 1'b1;
        endcase
    endfunction
    assign past_init = outside_init(state_raw_q);
    assign next_past_init = outside_init(state_d);

    always @(posedge step) begin
        state_raw_q <= state_d;
        gate_q <= gate_next;
        data_q <= data_next;
        ecc_q <= ecc_d;
        counter_q <= counter_d;
    end
endmodule
