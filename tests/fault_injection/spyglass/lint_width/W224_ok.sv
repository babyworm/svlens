module top(input logic [3:0] a, input logic [7:0] d, output logic [7:0] y);
  always_comb begin
    if (a != 4'h0) y = d;
    else   y = 8'h0;
  end
endmodule
