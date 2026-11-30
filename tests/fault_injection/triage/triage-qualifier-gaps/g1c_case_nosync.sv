module top (input logic clk_a, input logic clk_b, input logic rst_n, input logic [7:0] din, input logic vld_a, input logic [1:0] mode, output logic [7:0] dout);
    logic [7:0] data_a; logic vld_q, vld_s1, vld_s2;
    always_ff @(posedge clk_a or negedge rst_n)
        if (!rst_n) begin data_a <= 0; vld_q <= 0; end
        else begin vld_q <= vld_a; if (vld_a) data_a <= din; end
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) begin vld_s1 <= 0; vld_s2 <= 0; end
        else begin vld_s1 <= vld_q; vld_s2 <= vld_s1; end
    // negative: case capture with NO synchronized enable -> must be VIOLATION
    always_ff @(posedge clk_b or negedge rst_n)
        if (!rst_n) dout <= '0;
        else case (mode)
            2'd0: dout <= data_a;
            default: ;
        endcase
endmodule
