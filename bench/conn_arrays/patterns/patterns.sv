module tx(input wire [11:0] d, output wire [5:0] q [2]);
    assign q[0] = d[11:6];
    assign q[1] = d[5:0];
endmodule

module rx #(parameter int L = 1, R = 0)
   (input wire [3:0] i [L:R], output wire [7:0] q);
    assign q = {i[L], i[R]};
endmodule

module top #(parameter int MODE = 0)
   (input wire [11:0] a, b, output wire [7:0] left, right);
    wire [5:0] x [2], y [2];
    tx ta(a, x), tb(b, y);

    wire [3:0] u [2:3], v [6:5];
    wire [3:0] grid [4:5][2:3], words [4:7];
    wire [0:3] mirror [8:7][6:5];

    if (MODE == 0) begin : indexed
        assign u[2] = x[0][3:0];
        assign u[3] = x[1][3:0];
        assign v[6] = y[1][5:2];
        assign v[5] = y[0][5:2];
    end else if (MODE == 1) begin : positional
        assign u = '{x[0][3:0], x[1][3:0]};
        assign v = '{y[1][5:2], y[0][5:2]};
    end else if (MODE == 2) begin : literals
        assign u = '{4'hc, 4'h3};
        assign v = '{4'h5, 4'ha};
    end else if (MODE == 3) begin : keyed
        assign u = '{3:y[0][5:2], 2:y[1][5:2]};
        assign v = '{5:x[1][3:0], 6:x[0][3:0]};
    end else if (MODE == 4) begin : defaults
        assign u = '{default:x[1][5:2]};
        assign v = '{default:4'h9};
    end else if (MODE == 5) begin : override_key
        assign u = '{2:x[0][3:0], default:y[1][3:0]};
        assign v = '{5:4'h0, default:x[1][3:0]};
    end else if (MODE == 6) begin : repeat_word
        assign u = '{2{x[0][5:2]}};
        assign v = '{2{y[1][3:0]}};
    end else if (MODE == 7) begin : singleton
        wire [3:0] cfg0 [1], cfg1 [1];
        assign cfg0 = '{x[1][3:0]};
        assign cfg1 = '{y[0][3:0]};
        assign u[2] = cfg0[0];
        assign u[3] = '0;
        assign v[6] = '1;
        assign v[5] = cfg1[0];
    end else if (MODE == 8) begin : concat_slice
        assign u = '{{x[0][5:4], y[1][1:0]}, {x[1][3:2], y[0][1:0]}};
        assign v = '{y[1][2 +: 4], y[0][5 -: 4]};
    end else if (MODE == 9 || MODE == 12) begin : nested
        assign grid = '{'{x[0][3:0], x[1][3:0]}, '{y[1][5:2], y[0][5:2]}};
        if (MODE == 9) begin : pick_words
            assign u[2] = grid[4][2];
            assign u[3] = grid[4][3];
            assign v[6] = grid[5][2];
            assign v[5] = grid[5][3];
        end
    end else if (MODE == 10) begin : rows
        assign grid[4][2] = x[0][3:0];
        assign grid[4][3] = x[1][3:0];
        assign grid[5][2] = y[1][5:2];
        assign grid[5][3] = y[0][5:2];
    end else if (MODE == 11) begin : reverse_rows
        assign mirror[8][6] = y[0][3:0];
        assign mirror[8][5] = y[1][3:0];
        assign mirror[7][6] = x[1][5:2];
        assign mirror[7][5] = x[0][5:2];
    end else if (MODE == 13 || MODE == 14) begin : slices
        assign words[4] = x[0][3:0];
        assign words[5] = x[1][3:0];
        assign words[6] = y[1][5:2];
        assign words[7] = y[0][5:2];
        if (MODE == 14) begin : assign_slices
            assign u = words[4:5];
            assign v = words[6:7];
        end
    end

    // Each configuration keeps the same four port names.
    if (MODE == 10 || MODE == 12) begin : sinks
        rx l(grid[4], left);
        rx #(0,1) r(grid[5], right);
    end else if (MODE == 11) begin : sinks
        rx l(mirror[8], left);
        rx #(0,1) r(mirror[7], right);
    end else if (MODE == 13) begin : sinks
        rx l(words[4:5], left);
        rx #(0,1) r(words[6:7], right);
    end else begin : sinks
        rx l(u, left);
        rx #(0,1) r(v, right);
    end
endmodule
