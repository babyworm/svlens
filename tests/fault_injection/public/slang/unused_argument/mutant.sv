module top(input logic [7:0] d, input logic [7:0] e, output logic [7:0] q);
  function automatic logic [7:0] add2(input logic [7:0] x, input logic [7:0] y); return x + 8'd1; endfunction
  assign q = add2(d, e);
endmodule
