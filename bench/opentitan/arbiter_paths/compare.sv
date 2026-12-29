module changed(input wire clk_i, rst_ni, input wire [5:0] valid, flip,
               output wire [5:0] delta);
    wire [5:0] orig, alt;
    probe original(clk_i, rst_ni, valid, orig);
    probe modified(clk_i, rst_ni, valid ^ flip, alt);
    assign delta = orig ^ alt;
endmodule
