// Only the low output bit uses an index. The selected nibble has four possible source rows.
module cdc_path_candidates(input logic src_clk, dst_clk, input logic [3:0][7:0] data_i,
                           input logic [1:0] index_i, output logic [3:0] nibble_q,
                           output logic [1:0] pair_q);
    logic [3:0][7:0] rows_q;
    logic [3:0] payload_q;
    always_ff @(posedge src_clk) begin
        rows_q <= data_i;
        payload_q <= data_i[0][3:0];
    end
    wire [3:0] selected = rows_q[index_i][3:0];
    always_ff @(posedge dst_clk) begin
        nibble_q <= selected;
        pair_q <= {payload_q[3], payload_q[index_i]};
    end
endmodule
