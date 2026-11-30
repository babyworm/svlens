module top(input logic [7:0] a, input logic [7:0] b, output logic [3:0] y);
  function automatic logic [3:0] f(input logic [7:0] x, input logic [7:0] z);
    logic [7:0] s;
    s = x + z;
    return s[3:0];
  endfunction
  assign y = f(a, b);
endmodule
