module top(input logic [3:0] a, output logic [7:0] y);
  function automatic logic [7:0] f(input logic [3:0] x);
    f[3:0] = x;
    f[7:4] = 4'd0;
  endfunction
  assign y = f(a);
endmodule
