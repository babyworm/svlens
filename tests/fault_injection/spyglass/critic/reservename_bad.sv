module top(input logic [3:0] a, output logic [3:0] y);
  logic [3:0] signal;     // VHDL reserved word used as identifier
  logic [3:0] entity;
  assign signal = a;
  assign entity = ~signal;
  assign y = entity;
endmodule
