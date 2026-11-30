module t_w240p(input logic [7:0] a, output logic [3:0] y);
  assign y = a[3:0];          // a[7:4] never read
endmodule
