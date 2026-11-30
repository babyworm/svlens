module top(input logic [3:0] a, input logic [3:0] b, output logic [3:0] y);
  function automatic logic [3:0] f(input logic [3:0] x, input logic [3:0] z);
    logic [3:0] t;
    f = x & z;
    t = x | z;           // last statement does not assign function result
  endfunction
  assign y = f(a, b);
endmodule
