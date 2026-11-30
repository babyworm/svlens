module top(input logic [7:0] a, output logic q);
  assign q = a inside {[8'd5:8'd1]};
endmodule
