module t_w498(input logic [3:0] a, output logic [3:0] y);
  assign y[1:0] = a[1:0];
  assign y[3:2] = a[3:2];
endmodule
