module top(input logic [3:0] a, input logic [3:0] b, output logic [3:0] y);
  function automatic logic [3:0] f(input logic [3:0] x, input logic [3:0] z);
    logic [3:0] t;
    t = x | z;
    f = x & z;
  endfunction
  assign y = f(a, b);
endmodule
