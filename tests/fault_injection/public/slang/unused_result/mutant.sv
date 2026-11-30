module top(input logic [7:0] d, output logic [7:0] q);
  function automatic logic [7:0] inc(input logic [7:0] x); return x + 8'd1; endfunction
  always_comb begin
    q = d;
    inc(d);
  end
endmodule
