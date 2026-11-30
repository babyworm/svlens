typedef struct packed { logic [3:0] a; logic [3:0] b; } s_t;
typedef struct packed { logic [3:0] b; logic [3:0] a; } t_t;
module sub(input s_t i, output logic [3:0] y); assign y = i.a; endmodule
module top(input t_t x, output logic [3:0] y);
  sub u(.i(s_t'(x)), .y(y));
endmodule
