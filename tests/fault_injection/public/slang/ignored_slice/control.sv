module top(input logic [7:0] d, output logic [7:0] q);
  assign q = {>>{d}};
endmodule
