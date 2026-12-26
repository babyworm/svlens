module miter(
    input [74:0] controls,
    input valid, outstanding, execute,
    input [1:0] arrived, done, ready,
    output wire stable, load, access, mul, divi, sensitive
);
    decoder decode(.controls, .load, .access, .mul, .divi);
    wire [1:0] stall = {2{valid}} & ({2{outstanding}} | ({2{load}} & ~arrived));
    assign sensitive = stall[0] != stall[1];
    // Once a different stall is possible, each downstream reader may
    // independently choose either value. Nothing else couples the cones.
    wire [1:0] write = {2{access & execute}} & done;
    wire [1:0] wait_i = {2{~valid}} & ready;
    assign stable = !sensitive || (write[0] == write[1] && wait_i[0] == wait_i[1]);
endmodule
