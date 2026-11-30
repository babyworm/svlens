module top(output logic [7:0] y);
  localparam real R = 1.0e-300;
  assign y = (R > 0.0) ? 8'd1 : 8'd0;
endmodule
