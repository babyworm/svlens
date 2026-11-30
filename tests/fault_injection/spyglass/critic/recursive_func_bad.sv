module top(input logic [3:0] n, output logic [7:0] y);
  function automatic logic [7:0] tri_sum(input logic [3:0] k);
    if (k == 0) return 8'd0;
    return k + tri_sum(k - 1);   // recursive function
  endfunction
  assign y = tri_sum(n);
endmodule
