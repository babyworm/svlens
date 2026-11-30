module top(input logic [1:0] s, input logic a, input logic b, output logic y);
  always @(*) begin
    casex (s)
      2'b1x: y = a;
      default: y = b;
    endcase
  end
endmodule
