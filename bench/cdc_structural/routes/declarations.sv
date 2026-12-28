module top(input logic src_clk, dst_clk, input logic [2:0] din, output logic [8192:0] dst);
    logic x; always_ff @(posedge src_clk) x <= din[0];
    logic y; always_ff @(posedge src_clk) y <= din[1];
    logic z; always_ff @(posedge src_clk) z <= din[2];
    wire [127:0] row = {32{{2{x}}, {2{y}}}};
    wire [4095:0] spread = {32{row}};
    wire [8192:0] bus = {spread, z, spread};
    always_ff @(posedge dst_clk) dst <= bus;
endmodule
