module top(input logic [7:0] d, output logic [7:0] q);
  function automatic logic [7:0] f(input logic [7:0] x);
    return x;
  endfunction
  assign q = f(d);
endmodule
