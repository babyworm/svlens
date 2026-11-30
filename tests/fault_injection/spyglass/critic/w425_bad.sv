module top(input logic [3:0] a, input logic [3:0] k, output logic [3:0] y);
  function automatic logic [3:0] f(input logic [3:0] x);
    return x ^ k;        // function reads module-scope signal k, not an argument
  endfunction
  assign y = f(a);
endmodule
