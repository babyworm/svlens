module sub(input logic en, input logic a, input logic b, output logic y, output logic z);
  always_latch begin
    if (en) y <= a;
    if (en) z <= b;
  end
endmodule
module top(input logic en, input logic a, input logic b, output logic y, output logic z);
  sub u_sub(.en(en), .a(a), .b(b), .y(y), .z(z));
endmodule
