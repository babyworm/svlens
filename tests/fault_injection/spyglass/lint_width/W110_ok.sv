module child(input logic [7:0] d, output logic [7:0] q);
  assign q = ~d;
endmodule
module top(input logic [3:0] a, output logic [7:0] y);
  child u_child(.d({4'b0, a}), .q(y));
endmodule
