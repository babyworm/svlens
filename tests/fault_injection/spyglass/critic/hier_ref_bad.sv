module child(input logic [3:0] a, output logic [3:0] y);
  logic [3:0] internal;
  assign internal = ~a;
  assign y = a;
endmodule
module top(input logic [3:0] a, output logic [3:0] y, output logic [3:0] z);
  child u(.a(a), .y(y));
  assign z = u.internal;   // hierarchical (cross-module) reference
endmodule
