module top(input logic a, output logic y);
  logic t;
  always begin
    t = a;
    #5;
  end
  assign y = t;
endmodule
