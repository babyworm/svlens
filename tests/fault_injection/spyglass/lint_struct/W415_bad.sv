module t_w415(input logic a, input logic b, output wire y);
  assign y = a;
  assign y = b;         // second continuous driver on non-tristate net
endmodule
