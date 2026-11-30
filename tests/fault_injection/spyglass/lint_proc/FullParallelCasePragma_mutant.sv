module top(input logic [1:0] s, input logic a, input logic b, output logic y);
  always @(*) begin
    case (s) // synopsys full_case parallel_case
      2'd0: y = a;
      2'd1: y = b;
    endcase
  end
endmodule
