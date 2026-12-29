module top #(parameter int N = 4096) (
    input logic src_clk, dst_clk, tag_i, update,
    input logic [12:0] pick,
    input logic [N-1:0] data_i,
    output logic out);
    logic tag_q;
    always_ff @(posedge src_clk) tag_q <= tag_i;

    wire [N-1:0] words;
    for (genvar r = 0; r < N/64; ++r) begin : rows
        for (genvar c = 0; c < 64; ++c) begin : cols
            logic q;
            always_ff @(posedge dst_clk) q <= data_i[64*r+c];
            assign words[64*r+c] = q;
        end
    end
    wire [N:0] bus = {words, tag_q};
    always_ff @(posedge dst_clk) begin
        out <= tag_q ? 1'b0 : 1'b1;
        if (update) out <= bus[pick];
    end
endmodule
