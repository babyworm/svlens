module leaf(input logic [7:0] a, output logic [7:0] y);
  function automatic logic [7:0] inc(input logic [7:0] v);
    logic [7:0] tmp;
    tmp = v + 8'd1;
    return tmp;
  endfunction
  assign y = inc(a);
endmodule
module top(input logic [7:0] a, output logic [7:0] y);
  leaf u_leaf(.a(a), .y(y));
endmodule
