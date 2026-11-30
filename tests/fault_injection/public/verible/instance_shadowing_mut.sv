module top(input logic a, output logic y);
  logic t;
  always_comb begin : blk
    logic t;
    t = ~a;
  end
  assign y = t;
endmodule
