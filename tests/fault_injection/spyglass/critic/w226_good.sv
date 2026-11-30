module top(input logic [3:0] a, input logic [3:0] b, input logic [1:0] mode, output logic [3:0] y);
  always_comb begin
    case (mode)
      2'd0: y = a;
      2'd1: y = b;
      default: y = '0;
    endcase
  end
endmodule
