module pad(input logic en, input logic d, inout wire io);
  assign io = en ? d : 1'bz;
endmodule
module t_w287c(input logic en, input logic d, inout wire pin);
  pad u_pad(.en(en), .d(d), .io());           // inout io left unconnected
endmodule
