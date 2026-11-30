package cfg_pkg;
  localparam int W = 4;
endpackage
module sub import cfg_pkg::*; (input logic [W-1:0] a, output logic [W-1:0] y);
  assign y = ~a;
endmodule
module top import cfg_pkg::*; (input logic [W-1:0] a, output logic [W-1:0] y);
  sub u_sub(.a(a), .y(y));
endmodule
