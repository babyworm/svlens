module top(input logic en, input logic d, output logic q);
  always @(*) begin
    if (en) q = d;
  end
endmodule
