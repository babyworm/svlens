module sub(input logic [3:0] a, output logic [3:0] y); assign y = ~a; endmodule
module top(input logic [3:0] a, output logic [3:0] o);
  logic [3:0] mid;
  sub u0(.a(a), .y(mid));
  sub u1(.a(mid), .y(o));
endmodule
