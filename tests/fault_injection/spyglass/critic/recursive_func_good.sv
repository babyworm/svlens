module top(input logic [3:0] n, output logic [7:0] y);
  function automatic logic [7:0] tri_sum(input logic [3:0] k);
    logic [7:0] s;
    s = 0;
    for (int i = 1; i < 16; i++) if (i <= k) s += i;
    return s;
  endfunction
  assign y = tri_sum(n);
endmodule
