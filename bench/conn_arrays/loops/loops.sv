module driver(input wire [7:0] d, output wire [3:0] q [4:5]);
    assign q[4] = d[7:4];
    assign q[5] = d[3:0];
endmodule

module select_pin(input wire d, output wire q);
    assign q = d;
endmodule

module sink(input logic [3:0] d [1:0], output wire [7:0] q);
    assign q = {d[1], d[0]};
endmodule

module top #(parameter int MODE = 0) (
    input logic [7:0] a, b, input logic sel, output logic [7:0] q
);
    wire [3:0] x [4:5], y [4:5];
    wire pick;
    driver ta(a, x), tb(b, y);
    select_pin s(sel, pick);
    logic [3:0] z [1:0];
    if (MODE == 0) begin : copy
        always_comb for (int i = 0; i < 2; ++i) z[i] = x[5-i];
    end else if (MODE == 1) begin : swap
        always_comb for (int i = 1; i >= 0; i--) z[i] = x[4+i];
    end else if (MODE == 2) begin : choose
        always_comb for (int i = 0; i < 2; i++) z[i] = pick ? x[5-i] : y[4+i];
    end else if (MODE == 3) begin : tied
        always_comb for (int i = 0; i < 2; i++) z[1-i] = 1'b0 ? x[5-i] : y[4+i];
    end else if (MODE == 4) begin : skipped
        always_comb for (int i = 0; i < 1; i++) z[i] = x[5-i];
    end else if (MODE == 5) begin : overwritten
        always_comb for (int i = 0; i < 3; i++) z[i%2] = y[i < 1 ? 5 : 4];
    end else if (MODE == 6) begin : equal_arms
        always_comb for (int i = 0; i < 2; i++) z[i] = pick ? x[5-i] : x[5-i];
    end else if (MODE == 7) begin : equal_low
        always_comb for (int i = 0; i < 2; i++) z[i] = pick ? x[5-i] : x[5];
    end else if (MODE == 8) begin : empty
        always_comb for (int i = 0; i < 0; i++) z[i] = x[5-i];
    end
    sink r(z, q);
endmodule
