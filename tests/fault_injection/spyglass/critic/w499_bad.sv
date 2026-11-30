module top(input logic [3:0] a, output logic [7:0] y);
  function automatic logic [7:0] f(input logic [3:0] x);
    f[3:0] = x;          // bits [7:4] of the result never assigned
  endfunction
  assign y = f(a);
endmodule
