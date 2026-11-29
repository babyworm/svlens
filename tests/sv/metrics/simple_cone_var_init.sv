// simple_cone with variable initializers. `logic v = expr;` runs once at
// time zero, so sum and diff stay cone leaves instead of transforms.
module simple_cone (
    input  logic        clk,
    input  logic        rst_n,
    input  logic [7:0]  a,
    input  logic [7:0]  b,
    input  logic        sel,
    output logic [7:0]  y,
    output logic [7:0]  z
);

    logic [7:0] sum  = a + b;
    logic [7:0] diff = a - b;
    assign y = sel ? sum : diff;
    assign z = a & b;

endmodule
