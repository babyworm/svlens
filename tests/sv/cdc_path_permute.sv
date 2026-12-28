// Both bit mappings traverse the same expression, but exchange the two halves.
module cdc_path_permute(input logic src_clk, dst_clk, input logic [0:7] data_i,
                        output logic [11:4] capture_q);
    logic [0:7] launch_q;
    always_ff @(posedge src_clk) launch_q <= data_i;
    always_ff @(posedge dst_clk) capture_q <= {launch_q[4:7], launch_q[0:3]};
endmodule
