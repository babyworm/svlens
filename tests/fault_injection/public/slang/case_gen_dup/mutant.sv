module top #(parameter int MODE = 0) (input logic d, output logic q);
  case (MODE)
    0: begin : g0 assign q = d; end
    0: begin : g1 assign q = ~d; end
    default: begin : gd assign q = 1'b0; end
  endcase
endmodule
