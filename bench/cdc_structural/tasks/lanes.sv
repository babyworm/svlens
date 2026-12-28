module top #(parameter int MODE = 0, STAGES = 1)
    (input logic clk_a, clk_b, d, local_d, output logic q);
    logic src, side, first;
    always_ff @(posedge clk_a) src <= d;
    always_ff @(posedge clk_b) side <= local_d;

    task automatic capture(input logic [1:0] pair);
        first <= pair[0];
    endtask

    task automatic project(input logic [1:0] pair, output logic selected);
        selected = pair[0];
    endtask

    task automatic ascending(input logic [0:1] pair);
        first <= pair[0];
    endtask

    task automatic shifted(input logic [5:4] pair);
        first <= pair[4:4];
    endtask

    // Opposite index direction from capture's formal argument.
    wire [0:1] remote_last = {side, src}, local_last = {src, side};
    if (MODE == 0) always_ff @(posedge clk_b) capture({side, src});
    if (MODE == 1) always_ff @(posedge clk_b) capture({src, side});
    if (MODE == 2) always_ff @(posedge clk_b) begin
        logic tmp;
        project({side, src}, tmp);
        first <= tmp;
    end
    if (MODE == 3) always_ff @(posedge clk_b) begin
        logic tmp;
        project({src, side}, tmp);
        first <= tmp;
    end
    if (MODE == 4) always_ff @(posedge clk_b) ascending({src, side});
    if (MODE == 5) always_ff @(posedge clk_b) ascending({side, src});
    if (MODE == 6) always_ff @(posedge clk_b) capture(remote_last);
    if (MODE == 7) always_ff @(posedge clk_b) capture(local_last);
    if (MODE == 8) always_ff @(posedge clk_b) shifted({side, src});
    if (MODE == 9) always_ff @(posedge clk_b) shifted({src, side});

    if (STAGES == 1) assign q = first;
    else always_ff @(posedge clk_b) q <= first;
endmodule
