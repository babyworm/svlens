module t_uln(input logic a, input logic b, output logic y);
  wire hang;
  assign hang = a & b;  // driven net with no load (hanging)
  assign y = a | b;
endmodule
