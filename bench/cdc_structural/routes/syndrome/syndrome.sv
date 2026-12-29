// Seven checks overlap on seven bands of nine columns each.
// Column 63, including the separate spare FF, is unused.
module top #(
    parameter int N = 24
) (
    input logic src_clk, dst_clk, spare_i, payload_i,
    input logic [64*N-1:0] words_i,
    output logic q
);
    wire [64*N-1:0] matrix;
    wire [63:0] bus;
    wire [6:0] syndrome;
    logic spare;
    always_ff @(posedge src_clk) spare <= spare_i;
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
        if (k == 63) begin : unused_lane
            assign bus[k] = ^column ^ spare;
        end else begin : live_lane
            assign bus[k] = ^column;
        end
    end
    assign syndrome[0] = ^(bus & 64'h0000000007FFFFFF);
    assign syndrome[1] = ^(bus & 64'h0000000FFFFFFE00);
    assign syndrome[2] = ^(bus & 64'h00001FFFFFFC0000);
    assign syndrome[3] = ^(bus & 64'h003FFFFFF8000000);
    assign syndrome[4] = ^(bus & 64'h7FFFFFF000000000);
    assign syndrome[5] = ^(bus & 64'h7FFFE000000001FF);
    assign syndrome[6] = ^(bus & 64'h7FC000000003FFFF);
    always_ff @(posedge dst_clk) q <= ^syndrome;
endmodule
