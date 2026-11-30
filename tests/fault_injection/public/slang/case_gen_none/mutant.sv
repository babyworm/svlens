module top #(parameter int MODE = 2) (input logic d, output logic q);
  case (MODE)
    0: begin : g0 assign q = d; end
    1: begin : g1 assign q = ~d; end
  endcase
endmodule
