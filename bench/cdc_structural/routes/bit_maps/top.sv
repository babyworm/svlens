module top(input logic src_clk, dst_clk, input logic [7:0] din,
           output logic [7:0] first, second, again, mixed);
    logic [7:0] word;
    always_ff @(posedge src_clk) word <= din;
    always_ff @(posedge dst_clk) begin
        first <= {word[7], word[2], word[6], word[1], word[5], word[0], word[4], word[3]};
        second <= {word[7], word[2], word[5], word[1], word[6], word[0], word[4], word[3]};
        again <= {word[7], word[2], word[5], word[1], word[6], word[0], word[4], word[3]};
        mixed <= {word[7] ? word[0] : word[1], {3{word[3]}}, word[2] ? word[5:4] : word[7:6], word[3:2]};
    end
endmodule
