module child(input logic [3:0] p, output logic [3:0] y);
  assign y = p;
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  logic [0:3] rev;          // ascending range
  assign rev = a;
  child u(.p(rev), .y(y));  // reversed bit-order connection
endmodule
