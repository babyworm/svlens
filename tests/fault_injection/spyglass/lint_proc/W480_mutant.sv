module top(input logic [7:0] d, output logic p);
  logic [3:0] i;
  always @(*) begin
    p = 1'b0;
    for (i = 0; i < 8; i = i + 1) p = p ^ d[i];
  end
endmodule
