// The LSB is launch_q[8] at the source and capture_q[5] at the destination.
module cdc_path_slices(input logic src_clk, dst_clk, input logic [15:8] data_i,
                       output logic [0:5] capture_q);
    logic [15:8] launch_q;
    always_ff @(posedge src_clk) launch_q <= data_i;
    wire [3:0] payload = launch_q[13:10];
    always_ff @(posedge dst_clk) capture_q <= {1'b0, payload, 1'b0};
endmodule
