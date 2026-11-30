module t_uln(input logic a, input logic b, output logic y);
  wire hang;
  assign hang = a & b;
  assign y = hang | b;
endmodule
