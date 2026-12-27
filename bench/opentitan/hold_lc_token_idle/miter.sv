// Keep current token data arbitrary and expose only word-change flags.
module miter (
    input sw_we, sw_error, tap_we, tap_error,
    input [6:0] sw_addr, tap_addr,
    input [31:0] sw_wdata, tap_wdata,
    input [127:0] token,
    input [15:0] fsm,
    input [3:0] request, first, second, state, ack,
    input [`FREE-1:0] free,
    output command, valid_change, lc_safe, lc_safe_d, flash_safe, flash_safe_d,
    output lc_mask, lc_mask_d, projected, projected_d,
    output [3:0] changed, request_d, first_d, second_d, state_d, ack_d
);
    wire [127:0] token_d;
    wire [15:0] fsm_d;
    dut u(.*);

    for (genvar i = 0; i < 4; i++) begin
        assign changed[i] = token[i*32+:32] != token_d[i*32+:32];
    end
    // ResetSt, IdleSt, EscalateSt and InvalidSt.
    function automatic logic safe(input logic [15:0] s);
        safe = s == 16'b1100000001111011 || s == 16'b1111011010111100 ||
               s == 16'b1010100001010001 || s == 16'b1011110110011011;
    endfunction
    // Require a negative witness to start with a legal LC code.
    assign valid_change = (ack == 5 || ack == 10) && ack != ack_d;
    assign lc_safe = safe(fsm);
    assign lc_safe_d = safe(fsm_d);
    assign flash_safe = state <= 4;  // StIdle through StWait
    assign flash_safe_d = state_d <= 4;

    // The four LC states share these ones. Other LC bits are left free.
    assign lc_mask = (fsm & 16'h8010) == 16'h8010;
    assign lc_mask_d = (fsm_d & 16'h8010) == 16'h8010;
    // Off is 0101. A high bit 0 alone excludes the On comparison (1010).
    assign projected = lc_mask && request[0] && first[0] && second[0] && flash_safe;
    assign projected_d = lc_mask_d && request_d[0] && first_d[0] && second_d[0] && flash_safe_d;
endmodule
