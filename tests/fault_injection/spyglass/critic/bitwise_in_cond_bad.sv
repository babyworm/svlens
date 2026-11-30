module top(input logic [3:0] va, input logic [3:0] vb, input logic d, output logic y);
  always_comb begin
    if (va & vb) y = d;      // bit-wise operator on vectors used as condition
    else         y = 1'b0;
  end
endmodule
