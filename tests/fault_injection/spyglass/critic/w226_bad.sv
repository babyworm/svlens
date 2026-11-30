module top(input logic [3:0] a, input logic [3:0] b, output logic [3:0] y);
  localparam logic [1:0] MODE = 2'd1;
  always_comb begin
    case (MODE)      // constant case selector
      2'd0: y = a;
      2'd1: y = b;
      default: y = '0;
    endcase
  end
endmodule
