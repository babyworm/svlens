module top(input logic [7:0] d, input logic s, output logic [7:0] q);
  function automatic logic [7:0] pick(input logic [7:0] x, input logic c);
    if (c) return x;
    return 8'h0;
  endfunction
  assign q = pick(d, s);
endmodule
