module t_un(input logic a, output logic y);
  wire n1;              // net with loads but no driver
  wire n2;
  assign n2 = n1 | a;
  assign y  = n2;
endmodule
