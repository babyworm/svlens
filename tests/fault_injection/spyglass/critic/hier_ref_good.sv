module child(input logic [3:0] a, output logic [3:0] y, output logic [3:0] internal_o);
  logic [3:0] internal;
  assign internal = ~a;
  assign y = a;
  assign internal_o = internal;
endmodule
module top(input logic [3:0] a, output logic [3:0] y, output logic [3:0] z);
  child u(.a(a), .y(y), .internal_o(z));
endmodule
