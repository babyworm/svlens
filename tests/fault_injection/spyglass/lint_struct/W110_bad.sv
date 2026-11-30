module subw(input logic [7:0] d, output logic [7:0] q);
  assign q = d;
endmodule
module t_w110(input logic [3:0] a, output logic [7:0] y);
  subw u(.d(a), .q(y));       // 4-bit actual on 8-bit formal
endmodule
