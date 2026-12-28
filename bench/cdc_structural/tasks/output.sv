module top #(parameter int MODE = 0, STAGES = 1)
    (input logic clk_a, clk_b, d, local_d, output logic q);
    logic src, side, first;
    always_ff @(posedge clk_a) src <= d;
    always_ff @(posedge clk_b) side <= local_d;

    task automatic copy(input logic x, output logic r);
        r = x;
    endtask
    task automatic forward(input logic x, y, output logic z);
        copy(x, z);
    endtask
    task automatic reversed(output logic r, input logic x);
        r = x;
    endtask
    task automatic pick_second(output logic z, input logic x, y);
        reversed(z, y);
    endtask

    if (MODE == 0) always_ff @(posedge clk_b) begin
        logic tmp;
        forward(src, side, tmp);
        first <= tmp;
    end
    if (MODE == 1) always_ff @(posedge clk_b) begin
        logic tmp;
        forward(side, src, tmp);
        first <= tmp;
    end
    if (MODE == 2) always_ff @(posedge clk_b) begin
        logic tmp;
        pick_second(tmp, side, src);
        first <= tmp;
    end
    if (MODE == 3) always_ff @(posedge clk_b) begin
        logic tmp;
        pick_second(tmp, src, side);
        first <= tmp;
    end

    if (STAGES == 1) assign q = first;
    else always_ff @(posedge clk_b) q <= first;
endmodule
