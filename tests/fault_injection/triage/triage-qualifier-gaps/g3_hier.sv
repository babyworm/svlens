module sync2 (input logic clk, input logic rst_n, input logic d, output logic q);
    logic s1, s2;
    always_ff @(posedge clk or negedge rst_n)
        if (!rst_n) begin s1 <= 0; s2 <= 0; end else begin s1 <= d; s2 <= s1; end
    assign q = s2;
endmodule
module top (input logic clk_a, input logic clk_b, input logic rst_n, input logic [7:0] din, input logic vld_a, output logic [7:0] dout);
    logic [7:0] data_a; logic vld_q, unused;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin data_a <= 0; vld_q <= 0; end
        else begin vld_q <= vld_a; if (vld_a) data_a <= din; end
    sync2 u_sync (.clk(clk_b), .rst_n(rst_n), .d(vld_q), .q(unused));
    // gap 3: hierarchical reference as the qualifier leaf
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) dout <= '0; else if (u_sync.s2) dout <= data_a;
endmodule
