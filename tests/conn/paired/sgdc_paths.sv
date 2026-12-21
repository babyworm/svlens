module tx(input logic i,output logic o);
  assign o = i;
endmodule
module rx(input logic i,output logic o);
  assign o = i;
endmodule
module top(input logic clk,a,b,output wire y,z);
  wire x,w;
  tx u0(a,x),u1(b,w);
  rx r0(x,y),r1(w,z);
endmodule
