module a1(input logic d, output logic q); a2 u(.d(d), .q(q)); endmodule
module a2(input logic d, output logic q); a1 u(.d(d), .q(q)); endmodule
