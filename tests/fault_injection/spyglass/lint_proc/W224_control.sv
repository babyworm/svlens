module top(input logic [3:0] v, input logic a, output logic y);
  always @(*) begin
    if (v != 4'd0) y = a; else y = 1'b0;
  end
endmodule
