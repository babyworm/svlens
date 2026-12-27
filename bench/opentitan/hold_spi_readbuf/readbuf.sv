module step_check(
    input [36:0] state,
    input rst, scan_rst, csb,
    input [3:0] scan,
    input [5:0] sel_dp_i,
    input [7:0] opcode_i, s2p_byte_i,
    input [14:0] s2p_bitcnt_i,
    input s2p_valid_i, addr_4b_en_i,
    input [4:0] bitcnt,
    input [2:0] dummycnt,
    output [36:0] release_n, updated,
    output flip
);
    wire [36:0] ad, d;
    bank dut(.*);
    assign updated = (d & release_n) | (ad & ~release_n);
endmodule

module history(
    input step, rst, csb,
    output [31:0] address,
    output [3:0] main_st,
    output idx, flip,
    output reg [14:0] count
);
    reg [36:0] saved;
    wire [36:0] d, ad, release_n;
    wire [36:0] q = (saved & release_n) | (ad & ~release_n);
    wire [7:0] byte_i = count == 8 || count == 24 ? 8'h03 :
                        count == 30 ? 8'h3f : count == 32 ? 8'hff : 8'h00;
    bank dut(.state(q), .rst, .csb, .scan(4'b0101), .scan_rst(1'b1),
             .sel_dp_i(6'd1), .opcode_i(8'h03), .addr_4b_en_i(1'b0),
             .s2p_bitcnt_i(count), .s2p_valid_i(count[2:0] == 0), .s2p_byte_i(byte_i),
             .bitcnt(count == 33 ? 5'd7 : 5'd0), .dummycnt(3'd0), .flip, .ad, .d, .release_n);
    always @(posedge step) begin
        saved <= (d & release_n) | (ad & ~release_n);
        count <= rst && !csb ? count + 1 : 8;
    end
    assign {address, main_st, idx} = q;
endmodule
