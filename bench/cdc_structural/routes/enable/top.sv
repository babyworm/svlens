module top (
    input logic src_clk, dst_clk, rst_n, data_i, enable_i, side_i,
    output logic q
);
    logic src, first, en, side;
    always_ff @(posedge src_clk) src <= data_i;
    always_ff @(posedge dst_clk) begin
        first <= src;
        en <= enable_i;
        side <= side_i;
    end

    always_ff @(posedge dst_clk) begin
        if (en) q <= first;
    end
endmodule
