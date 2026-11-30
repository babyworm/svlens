module top(input logic [3:0] bus, input logic d, output logic q);
  always @(posedge bus) q <= d;   // multi-bit signal on edge event
endmodule
