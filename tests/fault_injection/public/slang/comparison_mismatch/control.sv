module top(input logic [1:0] sel, output logic q);
  typedef enum logic [1:0] {RD, WR} cmd_t;
  typedef enum logic [1:0] {OK, ERR} rsp_t;
  cmd_t c; rsp_t r;
  assign c = cmd_t'(sel);
  assign r = rsp_t'(sel);
  assign q = c == cmd_t'(r);
endmodule
