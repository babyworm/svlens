module top #(parameter int MODE = 0, STAGES = 1)
    (input logic clk_a, clk_b, d, local_d, output logic q);
    logic src, side, first;
    always_ff @(posedge clk_a) src <= d;
    always_ff @(posedge clk_b) side <= local_d;

    task automatic take(input logic x);
        first <= x;
    endtask
    task automatic forward(input logic x, y);
        take(x);
    endtask
    task automatic pick_second(input logic x, y);
        first <= y;
    endtask
    task automatic reordered(input logic x, y);
        pick_second(y, x);
    endtask
    task automatic take_local(input logic x);
        logic tmp;
        tmp = x;
        first <= tmp;
    endtask
    task automatic via_local(input logic x, y);
        take_local(x);
    endtask
    task automatic triple(input logic x, y);
        forward(x, y);
    endtask
    task automatic pick_low(input logic [1:0] pair);
        first <= pair[0];
    endtask
    task automatic packed_pair(input logic x, y);
        pick_low({y, x});
    endtask

    if (MODE == 0) always_ff @(posedge clk_b) forward(src, side);
    if (MODE == 1) always_ff @(posedge clk_b) forward(side, src);
    if (MODE == 2) always_ff @(posedge clk_b) reordered(src, side);
    if (MODE == 3) always_ff @(posedge clk_b) reordered(side, src);
    if (MODE == 4) always_ff @(posedge clk_b) via_local(src, side);
    if (MODE == 5) always_ff @(posedge clk_b) via_local(side, src);
    if (MODE == 6) always_ff @(posedge clk_b) triple(src, side);
    if (MODE == 7) always_ff @(posedge clk_b) triple(side, src);
    if (MODE == 8) always_ff @(posedge clk_b) packed_pair(src, side);
    if (MODE == 9) always_ff @(posedge clk_b) packed_pair(side, src);

    if (STAGES == 1) assign q = first;
    else always_ff @(posedge clk_b) q <= first;
endmodule
