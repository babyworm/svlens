module top(input logic [1:0] s, output logic [3:0] q);
  always_comb begin
    q = 4'h0;
    casez (s)
      2'b1?: q = 4'h1;
      2'b01: q = 4'h2;
      2'b00: q = 4'h3;
    endcase
  end
endmodule
