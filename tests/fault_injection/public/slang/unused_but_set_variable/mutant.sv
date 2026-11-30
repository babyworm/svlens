module top(input logic [7:0] d, output logic [7:0] q);
  logic [7:0] dead;
  assign dead = d + 8'd1;
  assign q = d;
endmodule
