module top(input logic [1:0] s, input logic a, input logic b, output logic y);
  always @(*) begin
    casez (s)
      2'b1?: y = a;
      default: y = b;
    endcase
  end
endmodule
