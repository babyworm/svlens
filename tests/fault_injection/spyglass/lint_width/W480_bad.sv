module top(input logic [7:0] a, output logic [3:0] cnt);
  logic [3:0] i;
  always_comb begin
    cnt = 4'd0;
    for (i = 4'd0; i < 4'd8; i = i + 4'd1) cnt = cnt + {3'b0, a[i[2:0]]};
  end
endmodule
