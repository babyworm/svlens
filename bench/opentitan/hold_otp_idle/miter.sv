// One rising edge. Q and every other state bit are unconstrained inputs.
module miter (
    input logic rst_ni,
    input logic [11:0] state_raw_q,
    input logic [7:0] gate_q,
    input logic [1919:0] data_q,
    input logic [239:0] ecc_q,
    input logic [4:0] counter_q,
    output logic [239:0] ecc_d,
    output logic [4:0] counter_d,
    input logic [`FREE_BITS-1:0] free_bits,
    output logic [11:0] state_d,
    output logic [7:0] gate_next,
    output logic [1919:0] data_next,
    output logic gate_changed, data_changed, buffer_reg_en, state_changed, update
);
    wire [7:0] gate_d, gate_reset;
    wire [1919:0] data_d, data_reset;
    otp_dut dut (
        .state_raw_q, .gate_q, .data_q, .free_bits,
        .ecc_q, .ecc_d, .counter_q, .counter_d,
        .state_d, .gate_d, .gate_reset, .data_d, .data_reset, .buffer_reg_en
    );

    assign gate_next = rst_ni ? gate_d : gate_reset;
    assign gate_changed = gate_q != gate_next;
    assign data_next = rst_ni ? data_d : data_reset;
    assign data_changed = data_q != data_next;
    assign update = gate_changed || data_changed || buffer_reg_en;
    assign state_changed = state_raw_q != state_d;
endmodule
