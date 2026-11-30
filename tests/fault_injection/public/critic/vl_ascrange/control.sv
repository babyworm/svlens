module sub(input logic [7:0] a, output logic [7:0] y);
  assign y = a;
endmodule
module top(input logic [7:0] a, output logic [7:0] y);
  logic [7:0] w;
  sub u(.a(a), .y(w));
  assign y = w;
endmodule
