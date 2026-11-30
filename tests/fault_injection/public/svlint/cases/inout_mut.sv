module sub(input logic oe, input logic d, inout wire pad);
  assign pad = oe ? d : 1'bz;
endmodule
module top(input logic oe, input logic d, inout tri pad);
  sub u_sub(.oe(oe), .d(d), .pad(pad));
endmodule
