module top(input logic [3:0] a, output logic [3:0] y);
  logic [3:0] sig_a;
  logic [3:0] ent_b;
  assign sig_a = a;
  assign ent_b = ~sig_a;
  assign y = ent_b;
endmodule
