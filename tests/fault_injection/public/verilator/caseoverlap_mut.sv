module top(input logic [1:0] s, input logic [3:0] a, output logic y);
  always_comb begin
    case (s)
      2'd0: y = a[0];
      2'd1: y = a[1];
      2'd1: y = a[2];
      default: y = a[3];
    endcase
  end
endmodule
