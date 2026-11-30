module child #(parameter logic [3:0] P = 4'd3) (output logic [3:0] q);
  assign q = P;
endmodule
module top(output logic [3:0] y);
  child #(.P(12)) u_child(.q(y));
endmodule
