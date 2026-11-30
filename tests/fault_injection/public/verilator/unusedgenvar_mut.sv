module top(input logic [3:0] a, output logic [3:0] y);
  genvar i, j;
  for (i = 0; i < 4; i++) begin : g
    assign y[i] = a[i];
  end
endmodule
