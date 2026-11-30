module top(input logic [7:0] d, input logic [2:0] n, output logic p);
  always @(*) begin
    p = 1'b0;
    for (int i = 0; i < 8; i++) if (i < n) p = p ^ d[i];
  end
endmodule
