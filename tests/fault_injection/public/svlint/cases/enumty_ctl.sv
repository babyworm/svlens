module sub(input logic clk, input logic go, output logic [1:0] st);
  typedef enum logic [1:0] {IDLE, RUN, DONE} state_t;
  state_t s;
  always_ff @(posedge clk) s <= go ? RUN : IDLE;
  assign st = s;
endmodule
module top(input logic clk, input logic go, output logic [1:0] st);
  sub u_sub(.clk(clk), .go(go), .st(st));
endmodule
