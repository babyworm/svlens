module top #(parameter int MODE = 0)
    (input logic clk_a, clk_b, d, local_d, output logic q, raw);
    logic src, side, first;
    always_ff @(posedge clk_a) src <= d;
    always_ff @(posedge clk_b) side <= local_d;
    always_ff @(posedge clk_b) q <= first;

    task automatic tap(input logic x);
        logic tmp;
        tmp = x;
        raw <= tmp;
    endtask

    task automatic ordered(input logic a, b);
        logic tmp;
        tmp = a;
        first <= tmp;
        tmp = b;
        raw <= tmp;
    endtask

    task automatic share(input logic x);
        logic tmp;
        tmp = x;
        first <= tmp;
        raw <= tmp;
    endtask

    task automatic unpack_pair(input logic [1:0] pair);
        logic tmp;
        tmp = pair[0];
        first <= tmp;
        raw <= pair[1];
    endtask

    task automatic replace_value(input logic discarded, kept);
        logic tmp;
        tmp = discarded;
        tmp = kept;
        first <= tmp;
        raw <= side;
    endtask

    // The safe serial chain cannot protect an independent raw tap.
    if (MODE == 0 || MODE == 1) always_ff @(posedge clk_b) first <= src;
    if (MODE == 0) always_ff @(posedge clk_b) tap(src);
    if (MODE == 1) always_ff @(posedge clk_b) tap(side);
    if (MODE == 2) always_ff @(posedge clk_b) ordered(src, side);
    if (MODE == 3) always_ff @(posedge clk_b) ordered(side, src);
    if (MODE == 4) always_ff @(posedge clk_b) share(src);
    if (MODE == 5) always_ff @(posedge clk_b) share(side);
    if (MODE == 6) always_ff @(posedge clk_b) unpack_pair({side, src});
    if (MODE == 7) always_ff @(posedge clk_b) unpack_pair({src, side});
    if (MODE == 8) always_ff @(posedge clk_b) replace_value(side, src);
    if (MODE == 9) always_ff @(posedge clk_b) replace_value(src, side);
endmodule
