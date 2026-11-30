module t_comb(input logic a, input logic b, output logic y);
  logic p, q;
  assign p = a & q;
  assign q = b | p;     // p -> q -> p combinational cycle
  assign y = q;
endmodule
