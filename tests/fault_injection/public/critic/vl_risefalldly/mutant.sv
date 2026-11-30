module top(input logic a, output wire y);
  assign #(1,2) y = a;
endmodule
