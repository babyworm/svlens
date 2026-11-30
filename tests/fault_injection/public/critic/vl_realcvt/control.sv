module top(output logic [7:0] y);
  localparam int R = 3;
  assign y = R[7:0];
endmodule
