module sub(input logic a, input logic b, output logic y, output logic z);
  always_comb begin
    y = a & b;
    z = a | b;
  end
endmodule
module top(input logic a, input logic b, output logic y, output logic z);
  sub u_sub(.a(a), .b(b), .y(y), .z(z));
endmodule
