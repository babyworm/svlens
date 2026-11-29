// simple_cone with its intermediate cones written as net declaration
// assignments. `wire w = expr;` is continuous and must contribute the same
// transforms as `logic w; assign w = expr;`.
module simple_cone (
    input  logic        clk,
    input  logic        rst_n,
    input  logic [7:0]  a,
    input  logic [7:0]  b,
    input  logic        sel,
    output logic [7:0]  y,
    output logic [7:0]  z
);

    wire [7:0] sum  = a + b;
    wire [7:0] diff = a - b;
    assign y = sel ? sum : diff;
    assign z = a & b;

endmodule
