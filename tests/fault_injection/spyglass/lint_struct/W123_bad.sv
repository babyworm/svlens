module t_w123(input logic a, output logic y);
  logic u;              // never assigned
  assign y = a & u;     // read of undriven variable
endmodule
