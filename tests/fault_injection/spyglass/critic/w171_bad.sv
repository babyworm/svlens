module top(input logic [1:0] s, input logic [1:0] k0, input logic [1:0] k1, input logic a, input logic b, output logic y);
  always_comb begin
    case (s)
      k0: y = a;     // non-constant case item
      k1: y = b;
      default: y = 1'b0;
    endcase
  end
endmodule
