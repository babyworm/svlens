module top(output real y);
  shortreal s;
  initial s = 1.5;
  assign y = real'(s);
endmodule
