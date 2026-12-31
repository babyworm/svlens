module top #(parameter int MODE = 0, STAGES = 1)
    (input logic clk_a, clk_b, d, local_d, output logic q);
    logic src, side, first;
    always_ff @(posedge clk_a) src <= d;
    always_ff @(posedge clk_b) side <= local_d;
    task automatic pick_second(input logic x, y);
        first <= y;
    endtask
    task automatic named(input logic x, y);
        pick_second(.y(x), .x(y));
    endtask
    if (MODE == 0) always_ff @(posedge clk_b) named(src, side);
    if (MODE == 1) always_ff @(posedge clk_b) named(side, src);
    if (STAGES == 1) assign q = first;
    else always_ff @(posedge clk_b) q <= first;
endmodule
