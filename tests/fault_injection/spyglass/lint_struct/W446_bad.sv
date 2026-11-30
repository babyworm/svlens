module t_w446(input logic a, input logic b, output logic y, output logic z);
  assign y = a & b;
  assign z = y | a;     // output port read inside module
endmodule
