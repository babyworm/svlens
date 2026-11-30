module top(input logic [3:0] bus, input logic d, output logic q);
  always @(posedge bus[0]) q <= d;
endmodule
