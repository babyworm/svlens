module top(input logic [3:0] a, input logic [3:0] k, output logic [3:0] y);
  function automatic logic [3:0] f(input logic [3:0] x, input logic [3:0] kk);
    return x ^ kk;
  endfunction
  assign y = f(a, k);
endmodule
