// Edge 0 is an observed request grant. Every subsequent step is one OTP
// edge with reset inactive. Initial state and all interface controls are free.
module miter (
    input clk,
    input [1:0] flash, sram,
    input [3:0] escalate,
    input enable, valid, ack, ready, mtx_grant,
    output [4:0] gnt,
    output granted, key_reg_en, nonce_reg_en, seed_valid_reg_en
);
    logic [9:0] state, state_d;
    logic [1:0] seed_cnt, seed_cnt_d, entropy_cnt, entropy_cnt_d;
    logic [4:0] mask, mask_d;

    dut control (.*);
    assign granted = |gnt;

    always @(posedge clk) begin
        state <= state_d;
        seed_cnt <= seed_cnt_d;
        entropy_cnt <= entropy_cnt_d;
        mask <= mask_d;
    end
endmodule
