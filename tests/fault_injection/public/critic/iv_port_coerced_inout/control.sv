module sub(input wire a, output wire y);
  assign y = a;
endmodule
module top(input wire a, output wire y); sub u(.a(a), .y(y)); endmodule
