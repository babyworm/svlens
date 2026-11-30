module top(input logic clk, input logic [3:0] i, output logic [3:0] o);
  logic t;
  always begin
    #0 t = ~t;
  end
  assign o = {3'b0, t};
endmodule
