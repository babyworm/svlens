// The address controls the read. A runtime selection does not wire all four lanes to the D input.
module cdc_path_index(input logic src_clk, dst_clk, input logic [3:0] data_i,
                      input logic [1:0] sel_i, output logic capture_q);
    logic [3:0] payload_q;
    logic [1:0] address_q;
    always_ff @(posedge src_clk) begin
        payload_q <= data_i;
        address_q <= sel_i;
    end
    always_ff @(posedge dst_clk) capture_q <= payload_q[address_q];
endmodule
