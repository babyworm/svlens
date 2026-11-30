module t_w446(input logic a, input logic b, output logic y, output logic z);
  logic t;
  assign t = a & b;
  assign y = t;
  assign z = t | a;
endmodule
