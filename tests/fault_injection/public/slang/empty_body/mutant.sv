module top(input logic en, input logic [7:0] d, output logic [7:0] q);
  always_comb begin
    q = 8'h0;
    if (en);
    q = d;
  end
endmodule
