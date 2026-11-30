module top(input logic [7:0] a, output logic [3:0] cnt);
  always_comb begin
    cnt = 4'd0;
    for (int i = 0; i < 8; i++) cnt = cnt + {3'b0, a[i]};
  end
endmodule
