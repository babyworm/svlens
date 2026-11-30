module sub(input logic [7:0] a, output logic [3:0] y);
  function automatic logic [3:0] clog2(input logic [7:0] v);
    return v[3:0];
  endfunction
  assign y = clog2(a);
endmodule
module top(input logic [7:0] a, output logic [3:0] y);
  sub u_sub(.a(a), .y(y));
endmodule
