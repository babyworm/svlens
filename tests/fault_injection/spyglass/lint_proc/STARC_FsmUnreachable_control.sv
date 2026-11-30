module top(input logic clk, input logic rst_n, input logic go, output logic busy);
  typedef enum logic [1:0] {IDLE, RUN, DONE, WAIT} st_t;
  st_t st, nx;
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) st <= IDLE; else st <= nx;
  always_comb begin
    nx = st;
    case (st)
      IDLE:   if (go) nx = RUN;
      RUN:    nx = WAIT;
      WAIT:   nx = DONE;
      DONE:   nx = IDLE;
      default: nx = IDLE;
    endcase
  end
  assign busy = (st == RUN);
endmodule
