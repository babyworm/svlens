// Each request column has N independent producers.
// A separate FF drives only column 2, which may be masked or out of range.
module top #(
    parameter int N = 32
) (
    input logic src_clk, dst_clk, extra_i,
    input logic [16*N-1:0] words_i,
    output logic [15:0] q
);
    wire [16*N-1:0] matrix;
    wire [15:0] columns, req;
    logic [15:0] prefix;
    logic extra;
    always_ff @(posedge src_clk) extra <= extra_i;
    for (genvar j = 0; j < N; j++) begin : g
        logic [15:0] src;
        always_ff @(posedge src_clk) src <= words_i[16*j+:16];
        assign matrix[16*j+:16] = src;
    end
    for (genvar k = 0; k < 16; k++) begin : lane
        wire [N-1:0] taps;
        for (genvar i = 0; i < N; i++) begin : row
            assign taps[i] = matrix[16*i+k];
        end
        if (k == 2) begin : added
            assign columns[k] = (|taps) | extra;
        end else begin : plain
            assign columns[k] = |taps;
        end
    end

    assign req = columns;
    always_comb begin
        prefix[0] = req[0];
        for (int i = 1; i < 16; i++) begin
            prefix[i] = prefix[i-1] | req[i];
        end
    end
    always_ff @(posedge dst_clk) q <= prefix;
endmodule
