// Test 111 (negative pair, FP pattern 3): an OTP buffered-partition
// output captured in the destination domain WITHOUT any receiver
// synchronizer, mirroring top_earlgrey's HW_CFG partition
// (gen_partitions[2]): otp_ctrl_part_buf gates its buffer register
// with dout_gate_q (data_o = Unlocked ? data : DataDefault) and the
// consumers decode the broadcast fields combinationally --
//   (a) sram_ctrl-style enable_e equality decode
//       (otp_en_sram_ifetch_i == Enabled) gating a capture flop, and
//   (b) keymgr-style direct capture of the raw gated data bus
//       (otp_device_id_i into the advance matrix).
// The buffer is written once during init and the gate only flips on
// unlock / terminal error, so the design treats the output as
// quasi-static -- but there is no synchronizer, handshake or async
// FIFO on either path, so quasi-static intent alone does not clear
// the crossings: both sources (dout_gate_q, data_q) into both capture
// flops stay VIOLATION (582 = 2 sources x 291 dests in top_earlgrey).
//
// Expected: 4 violations, 0 cautions, 0 infos, 4 crossings.

module otp_ctrl_ecc_reg #(
    parameter int Width = 16
) (
    input  logic             clk_i,
    input  logic             rst_ni,
    input  logic             wren_i,
    input  logic [Width-1:0] wdata_i,
    output logic [Width-1:0] data_o
);
    logic [Width-1:0] data_q;
    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni)      data_q <= '0;
        else if (wren_i)  data_q <= wdata_i;
    end
    assign data_o = data_q;
endmodule

module otp_ctrl_part_buf (
    input  logic        clk_i,
    input  logic        rst_ni,
    input  logic        wren_i,
    input  logic        unlock_i,
    input  logic [15:0] wdata_i,
    output logic [15:0] data_o
);
    typedef enum logic [7:0] {Unlocked = 8'h5A, Locked = 8'hA5} access_e;
    access_e dout_gate_d, dout_gate_q;
    logic [15:0] data;

    assign dout_gate_d = unlock_i ? Unlocked : Locked;
    always_ff @(posedge clk_i or negedge rst_ni) begin
        if (!rst_ni) dout_gate_q <= Locked;
        else         dout_gate_q <= dout_gate_d;
    end

    otp_ctrl_ecc_reg u_otp_ctrl_ecc_reg (
        .clk_i, .rst_ni, .wren_i, .wdata_i, .data_o(data));

    // Hardware output gating, as in otp_ctrl_part_buf.
    assign data_o = (dout_gate_q == Unlocked) ? data : 16'h5A5A;
endmodule

module neg_otp_hwcfg_direct_capture (
    input  logic        clk_src_i,
    input  logic        rst_src_ni,
    input  logic        clk_dst_i,
    input  logic        rst_dst_ni,
    input  logic        wren_i,
    input  logic        unlock_i,
    input  logic [15:0] wdata_i,
    input  logic [7:0]  payload_i,
    output logic [7:0]  decoded_o,
    output logic [15:0] direct_o
);
    logic [15:0] hw_cfg_data;
    otp_ctrl_part_buf u_part_buf (
        .clk_i(clk_src_i), .rst_ni(rst_src_ni), .wren_i, .unlock_i,
        .wdata_i, .data_o(hw_cfg_data));

    // (a) Combinational enable_e equality decode, no synchronizer.
    logic en_ifetch;
    assign en_ifetch = (hw_cfg_data[7:0] == 8'hA5);  // Enabled

    always_ff @(posedge clk_dst_i or negedge rst_dst_ni) begin
        if (!rst_dst_ni) begin
            decoded_o <= '0;
            direct_o  <= '0;
        end else begin
            decoded_o <= en_ifetch ? payload_i : '0;
            direct_o  <= hw_cfg_data;  // (b) raw gated bus capture
        end
    end
endmodule
