module top(input logic [1:0] s, input logic [1:0] a, output logic y);
  always_comb begin
    casex (s)
      2'b1x: y = a[1];
      default: y = a[0];
    endcase
  end
endmodule
