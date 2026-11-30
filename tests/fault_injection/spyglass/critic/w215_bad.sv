module top(input logic [3:0] a, output logic y);
  integer i;
  assign i = a;
  assign y = i[2];       // bit-select of an integer variable
endmodule
