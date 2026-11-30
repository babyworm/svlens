module top(input logic a, output logic y);
  logic t;
  always_comb begin : blk
    t = ~a;
  end
  assign y = t;
endmodule
