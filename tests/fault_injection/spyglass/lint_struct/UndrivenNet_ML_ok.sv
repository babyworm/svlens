module t_un(input logic a, output logic y);
  wire n1;
  wire n2;
  assign n1 = ~a;
  assign n2 = n1 | a;
  assign y  = n2;
endmodule
