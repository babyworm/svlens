module a1(input logic d, output logic q); assign q = d; endmodule
module a2(input logic d, output logic q); a1 u(.d(d), .q(q)); endmodule
