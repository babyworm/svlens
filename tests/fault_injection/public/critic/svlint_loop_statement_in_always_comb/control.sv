module top(input logic [3:0] a, output logic [3:0] y);
  always_comb begin
    y = {a[0], a[1], a[2], a[3]};
  end
endmodule
