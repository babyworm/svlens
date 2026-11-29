// A net declaration assignment (`wire w = expr;`) is a continuous assignment.
// A variable initializer (`logic v = expr;`) is evaluated once and is not.
module net_decl_src(output logic [7:0] o_data);
    assign o_data = 8'h5A;
endmodule

module net_decl_sink(input logic [7:0] i_data);
endmodule

module net_decl_sink4(input logic [3:0] i_data);
endmodule

module net_decl_assignment_top;
    logic [7:0] raw;
    logic [7:0] other;

    net_decl_src u_src(.o_data(raw));
    net_decl_src u_other(.o_data(other));

    wire [7:0] copied = raw;
    wire [3:0] low = raw[3:0];
    logic [7:0] snapshot = other;

    net_decl_sink u_copied(.i_data(copied));
    net_decl_sink4 u_low(.i_data(low));
    net_decl_sink u_snapshot(.i_data(snapshot));
endmodule
