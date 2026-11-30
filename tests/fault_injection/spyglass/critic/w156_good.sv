module child(input logic [3:0] p, output logic [3:0] y);
  assign y = p;
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  logic [3:0] fwd;
  assign fwd = a;
  child u(.p(fwd), .y(y));
endmodule
