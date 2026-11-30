module top(input logic [1:0] s, output logic [3:0] q);
  always_comb begin
    casez (s)
      2'b1?: q = 4'h1;
      2'b11: q = 4'h2;
      default: q = 4'h0;
    endcase
  end
endmodule
