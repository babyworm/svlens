module top(input logic [3:0] va, input logic [3:0] vb, input logic d, output logic y);
  always_comb begin
    if ((va != 4'd0) && (vb != 4'd0)) y = d;
    else                              y = 1'b0;
  end
endmodule
