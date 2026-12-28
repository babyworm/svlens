module top(input logic clk_a, clk_b, d, output logic zero_q, one_q, raw_and, raw_or);
    logic src, blocked_and, blocked_or;
    always_ff @(posedge clk_a) src <= d;
    task automatic capture(input logic x);
        logic tmp;
        blocked_and <= x & 1'b0;
        tmp = x | 1'b1;
        blocked_or <= tmp;
        raw_and <= x & 1'b1;
        tmp = x | 1'b0;
        raw_or <= tmp;
    endtask
    always_ff @(posedge clk_b) capture(src);
    always_ff @(posedge clk_b) begin
        zero_q <= blocked_and;
        one_q <= blocked_or;
    end
endmodule
