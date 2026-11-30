module pad(input logic en, input logic d, inout wire io);
  assign io = en ? d : 1'bz;
endmodule
module t_fio(input logic en, input logic d, inout wire pin, output logic y);
  pad u_pad(.en(en), .d(d), .io(pin));
  assign y = d;
endmodule
