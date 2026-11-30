module t_w240(input logic a, input logic b, output logic y);
  assign y = a;         // input b never read
endmodule
