module top(input logic en, input logic [3:0] a, output logic [3:0] y, output logic [3:0] z);
  always_comb begin
    y = 4'd0; z = 4'd0;
    if (en) begin
      y = a;
      z = a;
    end
  end
endmodule
