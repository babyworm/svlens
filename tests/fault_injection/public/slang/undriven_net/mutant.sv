module leaf(input logic [7:0] a, output logic [7:0] y);
  assign y = a;
endmodule
module top(output logic [7:0] q);
  wire [7:0] n;
  leaf u0(.a(n), .y(q));
endmodule
