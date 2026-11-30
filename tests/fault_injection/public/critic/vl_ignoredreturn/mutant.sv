module top(input logic [3:0] a, output logic [3:0] y);
  function automatic logic [3:0] inc(input logic [3:0] x); return x + 4'd1; endfunction
  always_comb begin y = a; inc(a); end
endmodule
