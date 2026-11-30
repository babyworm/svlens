module sub(input logic en, input logic d, output logic y);
  always_comb begin
    if (en) y = d;
  end
endmodule
module top(input logic en, input logic d, output logic y);
  sub u_sub(.en(en), .d(d), .y(y));
endmodule
