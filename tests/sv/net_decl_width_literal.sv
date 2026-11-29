// A bare integer literal in a net declaration assignment is RTL like the
// same literal in `assign`, so --check-convention must flag both. A net
// delay and a variable initializer are not continuous RTL expressions.
module net_decl_width_literal (
    input  logic [7:0] a_i,
    input  logic [7:0] b_i,
    output logic [7:0] y_o,
    output logic [7:0] z_o
);
    wire [7:0] w = a_i + 5;
    wire [7:0] #2 delayed = b_i;
    logic [7:0] snapshot = a_i + 7;
    assign y_o = w ^ delayed ^ snapshot;
    assign z_o = b_i + 3;
endmodule
