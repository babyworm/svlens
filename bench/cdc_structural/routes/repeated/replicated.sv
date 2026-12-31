module source(input logic src_clk, x, y, output logic a, b);
    always_ff @(posedge src_clk) begin
        a <= x;
        b <= y;
    end
endmodule

module sink(input logic dst_clk, input logic PACKED d UNPACKED, output logic q);
    always_ff @(posedge dst_clk) q <= d[INDEX];
endmodule

module top(input logic src_clk, dst_clk, x, y, output logic q);
    wire a, b;
    source tx(src_clk, x, y, a, b);
    wire PACKED data UNPACKED;
    assign data = PATTERN;
    sink rx(dst_clk, data, q);
endmodule
