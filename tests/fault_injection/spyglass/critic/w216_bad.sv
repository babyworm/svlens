module top(input logic [3:0] a, output logic [1:0] y);
  integer i;
  assign i = a;
  assign y = i[2:1];     // part-select of an integer variable
endmodule
