package p; localparam int W = 8; endpackage
module top(input logic [p::W-1:0] a, output logic [p::W-1:0] y); assign y = a; endmodule
