module pad(input logic en, input logic d, inout wire io);
  assign io = en ? d : 1'bz;
endmodule
module t_fio(input logic en, input logic d, output logic y);
  wire flt;                    // inout net with no other connection, not a top port
  pad u_pad(.en(en), .d(d), .io(flt));
  assign y = d;
endmodule
