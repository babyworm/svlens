module sub(input logic [3:0] a, output logic [3:0] y);
  function automatic logic [3:0] inc(input logic [3:0] v);
    logic [3:0] t;
    t = v + 4'd1;
    return t;
  endfunction
  assign y = inc(a);
endmodule
module top(input logic [3:0] a, output logic [3:0] y);
  sub u_sub(.a(a), .y(y));
endmodule
