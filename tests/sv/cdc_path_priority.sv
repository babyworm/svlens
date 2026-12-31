// With three possible branches, keep an example of each role.
module cdc_path_priority(
    input logic src_clk, dst_clk, mask_i, enable_i,
    input logic [1:0] payload_i,
    output logic capture_q
);
    logic [1:0] payload_q;
    always_ff @(posedge src_clk) payload_q <= payload_i;
    wire first_data = payload_q[0] & mask_i;
    wire other_data = payload_q[0] | enable_i;
    wire guard = payload_q[1];
    wire chosen = guard ? first_data : other_data;
    always_ff @(posedge dst_clk) capture_q <= chosen;
endmodule
