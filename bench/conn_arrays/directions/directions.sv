module digit(input wire [3:0] d, output wire [3:0] q);
    assign q = d;
endmodule

module pair_source(input wire [7:0] d, output wire [3:0] q [6:7]);
    assign q[6] = d[7:4];
    assign q[7] = d[3:0];
endmodule

module pair_sink #(parameter integer L = 3, R = 2)
    (input wire [3:0] d [L:R], output wire [7:0] y);
    assign y = {d[L], d[R]};
endmodule

module grid_sink(input wire [3:0] d [3:2][4:5], output wire [15:0] y);
    assign y = {d[3][4], d[3][5], d[2][4], d[2][5]};
endmodule

module array_directions(
    input wire [3:0] a, b, c, d,
    input wire [7:0] e,
    output wire [7:0] direct_o, same_o, copy_o, swap_o, output_o, partial_o,
    output wire [15:0] grid_o
);
    wire [3:0] words [6:7];
    digit p0(a, words[6]), p1(b, words[7]);
    pair_sink direct(words, direct_o);
    pair_sink #(0, 1) same(words, same_o);

    wire [3:0] copy_words [3:2], swapped [3:2];
    assign copy_words = words;
    assign swapped[3] = words[7];
    assign swapped[2] = words[6];
    pair_sink copied(copy_words, copy_o);
    pair_sink manual(swapped, swap_o);

    wire [3:0] relay [3:2];
    pair_source pair_tx(e, relay);
    pair_sink from_output(relay, output_o);

    wire [3:0] partial [5:4];
    assign partial[4] = words[7];
    pair_sink #(0, 1) missing(partial, partial_o);

    wire [3:0] grid [8:9][7:6];
    assign grid[8][7] = words[6];
    assign grid[8][6] = words[7];
    digit p2(c, grid[9][7]), p3(d, grid[9][6]);
    grid_sink nested(grid, grid_o);
endmodule
