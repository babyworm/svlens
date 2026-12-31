// Independent column parities. The optional boundary FF distinguishes
// an entirely masked source from one feeding both checks.
module top #(
    parameter int N = 22,
    parameter bit EXTRA = 0
) (
    input logic src_clk, dst_clk, extra_i,
    input logic [64*N-1:0] words_i,
    output logic [1:0] q
);
    wire [64*N-1:0] matrix;
    wire [63:0] bus;
    wire [1:0] parity;
    for (genvar i = 0; i < N; i++) begin : g
        logic [63:0] src;
        always_ff @(posedge src_clk) src <= words_i[i*64+:64];
        assign matrix[i*64+:64] = src;
    end
    for (genvar k = 0; k < 64; k++) begin : lane
        wire [N-1:0] column;
        for (genvar j = 0; j < N; j++) begin : row
            assign column[j] = matrix[j*64+k];
        end
        if (EXTRA && k == 31) begin : extra
            logic src;
            always_ff @(posedge src_clk) src <= extra_i;
            assign bus[k] = ^column ^ src;
        end else begin : ordinary
            assign bus[k] = ^column;
        end
    end
    assign parity[0] = ^(bus & 64'h00000000FFFFFFFF);
    assign parity[1] = ^(bus & 64'hFFFFFFFF00000000);
    always_ff @(posedge dst_clk) q <= parity;
endmodule
