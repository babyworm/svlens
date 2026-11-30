module top(input logic clk, input logic rst, output logic [1:0] o);
  typedef enum logic [1:0] {IDLE, RUN, DONE} st_t;
  st_t s;
  always_ff @(posedge clk)
    if (rst) s <= IDLE;
    else case (s)
      IDLE: s <= RUN;
      RUN:  s <= DONE;
      DONE: s <= IDLE;
      default: s <= IDLE;
    endcase
  assign o = s;
endmodule
