module top(input logic [1:0] s, output logic [3:0] y);
  always_comb unique case (s)
    2'd0: y = 4'd1; 2'd1: y = 4'd2; 2'd2: y = 4'd4; 2'd3: y = 4'd8;
    default: y = 4'd0;
  endcase
endmodule
