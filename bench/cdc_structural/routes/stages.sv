// Substitute the last D expression from stages.csv, directly or through the wire.
module top(input logic src_clk, dst_clk, input logic [3:0] d, output logic [3:0] q);
    logic [3:0] launch_q, first_q, second_q;
    always_ff @(posedge src_clk) launch_q <= d;
    wire [3:0] final_d = second_q;
    always_ff @(posedge dst_clk) begin
        first_q <= launch_q;
        second_q <= first_q;
        q <= final_d;
    end
endmodule
