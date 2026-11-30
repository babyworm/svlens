module sub #(parameter int W = 1)(output logic [7:0] y); assign y = 8'(W); endmodule
module top(output logic [7:0] y);
  sub u(.y(y));
  defparam u.W = 2;
  defparam u.W = 3;
endmodule
