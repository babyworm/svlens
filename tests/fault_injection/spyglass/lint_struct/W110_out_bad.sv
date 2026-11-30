module subw(input logic [7:0] d, output logic [7:0] q);
  assign q = d;
endmodule
module t_w110o(input logic [7:0] a, output logic [15:0] y);
  subw u(.d(a), .q(y));       // 8-bit formal output into 16-bit actual
endmodule
