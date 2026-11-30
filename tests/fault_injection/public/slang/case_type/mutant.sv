module top(input int s, output logic [3:0] q);
  always_comb begin
    case (s)
      0:   q = 4'h1;
      1.5: q = 4'h2;
      default: q = 4'h0;
    endcase
  end
endmodule
