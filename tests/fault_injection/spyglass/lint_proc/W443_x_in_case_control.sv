module top(input logic [1:0] s, input logic a, input logic b, output logic y);
  always @(*) begin
    case (s)
      2'b00, 2'b01: y = a;
      2'b10: y = b;
      default: y = 1'b0;
    endcase
  end
endmodule
