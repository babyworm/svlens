// The three payloads are unrestricted. Report only their change flags.
module miter (
    input [1:0] flash, sram,
    input [3:0] escalate,
    input enable, valid, ack, ready, grant, src_c,
    input [63:0] src_a, src_b,
    input [9:0] state,
    input [127:0] k,
    input [255:0] n,
    input v,
    input [`FREE-1:0] free,
    output pending, we_k, we_n, we_v,
    output [9:0] state_d,
    output quiet, quiet_d, held, changed_k, changed_n, changed_v
);
    wire [127:0] k_d;
    wire [255:0] n_d;
    wire v_d;
    dut u(.*);

    // Escalation can also lead to the terminal ErrorSt.
    function automatic logic safe_state(input logic [9:0] s);
        safe_state = s == 10'b0111100000 || s == 10'b0001111101 || s == 10'b1011010011;
    endfunction
    assign quiet = safe_state(state);
    assign quiet_d = safe_state(state_d);
    assign changed_k = k != k_d;
    assign changed_n = n != n_d;
    assign changed_v = v != v_d;
    assign held = !(changed_k || changed_n || changed_v);
endmodule
