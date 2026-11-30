module top(input logic en, input logic [7:0] d, output logic [7:0] q);
  always_comb begin
    if (en) q = d;
    else q = 8'h0;
  end
endmodule
